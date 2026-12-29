#include "state.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <climits>
#include <cstddef>
#include <fcntl.h>
#include <mutex>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace ytsteer {

namespace {

std::mutex& state_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::vector<std::string> split_lines(const std::string& data) {
    std::vector<std::string> lines;
    std::size_t pos = 0;
    while (pos < data.size()) {
        const std::size_t nl = data.find('\n', pos);
        if (nl == std::string::npos) {
            lines.push_back(data.substr(pos));
            break;
        }
        lines.push_back(data.substr(pos, nl - pos));
        pos = nl + 1;
    }
    return lines;
}

std::vector<std::string> split_fields(const std::string& line) {
    std::vector<std::string> fields;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line.at(i) == ' ' || line.at(i) == '\t')) {
            ++i;
        }
        if (i >= line.size()) {
            break;
        }
        const std::size_t start = i;
        while (i < line.size() && line.at(i) != ' ' && line.at(i) != '\t') {
            ++i;
        }
        fields.push_back(line.substr(start, i - start));
    }
    return fields;
}

bool parse_int64(const std::string& text, int64_t& value) {
    if (text.empty()) {
        return false;
    }
    const char* begin = text.data();
    const char* end = begin + text.size();
    if (*begin == '+') {
        ++begin;
    }
    if (begin == end) {
        return false;
    }
    int64_t parsed = 0;
    const std::from_chars_result res = std::from_chars(begin, end, parsed, 10);
    if (res.ec != std::errc() || res.ptr != end) {
        return false;
    }
    value = parsed;
    return true;
}

bool is_unsigned_digits(const std::string& text) {
    if (text.empty()) {
        return false;
    }
    for (const char ch : text) {
        if (ch < '0' || ch > '9') {
            return false;
        }
    }
    return true;
}

int int_from_field(const std::string& text) {
    int64_t value = 0;
    if (!parse_int64(text, value)) {
        return 0;
    }
    if (value < static_cast<int64_t>(INT_MIN)) {
        return INT_MIN;
    }
    if (value > static_cast<int64_t>(INT_MAX)) {
        return INT_MAX;
    }
    return static_cast<int>(value);
}

std::string first_field(const std::vector<std::string>& fields) {
    if (fields.empty()) {
        return {};
    }
    return fields.at(0);
}

std::string join_lines(const std::vector<std::string>& lines) {
    std::string out;
    for (const std::string& line : lines) {
        out += line;
        out += '\n';
    }
    return out;
}

void append_line(const std::string& path, const std::string& line) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg): POSIX open is variadic for O_CREAT mode
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        return;
    }
    std::size_t offset = 0;
    while (offset < line.size()) {
        const ssize_t written =
            ::write(fd, line.data() + static_cast<std::ptrdiff_t>(offset), line.size() - offset);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        offset += static_cast<std::size_t>(written);
    }
    (void)::close(fd);
}

double elapsed_seconds(int64_t now, int64_t ts) {
    return static_cast<double>(now) - static_cast<double>(ts);
}

bool within_window(int64_t now, int64_t ts, double seconds) {
    return elapsed_seconds(now, ts) < seconds;
}

bool matches_address_line(const std::string& line, const Config& cfg) {
    constexpr std::size_t prefix_len = 9;
    if (line.compare(0, prefix_len, "address=/", prefix_len) != 0) {
        return false;
    }
    for (const std::string& host : cfg.frontend_hosts) {
        if (line.size() < prefix_len + host.size() + 1) {
            continue;
        }
        if (line.compare(prefix_len, host.size(), host) == 0
            && line.at(prefix_len + host.size()) == '/') {
            return true;
        }
    }
    return false;
}

bool matches_conf_file_line(const std::string& line) {
    constexpr std::size_t prefix_len = 10;
    constexpr std::size_t suffix_len = 21;
    if (line.size() < prefix_len + suffix_len) {
        return false;
    }
    if (line.compare(0, prefix_len, "conf-file=", prefix_len) != 0) {
        return false;
    }
    return line.compare(line.size() - suffix_len, suffix_len, "ytsteer-frontend.conf", suffix_len)
           == 0;
}

bool is_whitespace(char ch) {
    return std::isspace(static_cast<unsigned char>(ch)) != 0;
}

std::string first_whitespace_token(const std::string& data) {
    const std::vector<std::string> lines = split_lines(data);
    for (const std::string& line : lines) {
        std::size_t i = 0;
        while (i < line.size() && is_whitespace(line.at(i))) {
            ++i;
        }
        if (i >= line.size()) {
            continue;
        }
        const std::size_t start = i;
        while (i < line.size() && !is_whitespace(line.at(i))) {
            ++i;
        }
        return line.substr(start, i - start);
    }
    return {};
}

struct PruneRow {
    std::string ip;
    std::string cls;
    int64_t ts = 0;
};

}  // namespace

std::string state_wan(const std::string& path) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return {};
    }
    std::vector<std::string> values;
    for (const std::string& line : split_lines(data)) {
        const std::vector<std::string> fields = split_fields(line);
        if (fields.empty() || fields.at(0) != "wan") {
            continue;
        }
        if (fields.size() >= 2) {
            values.push_back(fields.at(1));
        } else {
            values.emplace_back();
        }
    }
    if (values.empty()) {
        return {};
    }
    std::string out;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i > 0) {
            out += '\n';
        }
        out += values.at(i);
    }
    while (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return out;
}

std::optional<std::string> state_g(const std::string& path, int block) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return std::nullopt;
    }
    for (const std::string& line : split_lines(data)) {
        const std::vector<std::string> fields = split_fields(line);
        if (fields.empty()) {
            continue;
        }
        int64_t value = 0;
        if (!parse_int64(fields.at(0), value) || value != static_cast<int64_t>(block)) {
            continue;
        }
        if (fields.size() >= 2) {
            return fields.at(1);
        }
        return std::nullopt;
    }
    return std::nullopt;
}

std::optional<std::string> state_status(const std::string& path, int block) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return std::nullopt;
    }
    for (const std::string& line : split_lines(data)) {
        const std::vector<std::string> fields = split_fields(line);
        if (fields.empty()) {
            continue;
        }
        int64_t value = 0;
        if (!parse_int64(fields.at(0), value) || value != static_cast<int64_t>(block)) {
            continue;
        }
        if (fields.size() >= 3) {
            return fields.at(2);
        }
        return std::nullopt;
    }
    return std::nullopt;
}

std::vector<BlockState> state_usable(const std::string& path) {
    const std::scoped_lock lock(state_mutex());
    std::vector<BlockState> result;
    std::string data;
    if (!read_file(path, data)) {
        return result;
    }
    for (const std::string& line : split_lines(data)) {
        const std::vector<std::string> fields = split_fields(line);
        if (fields.empty() || !is_unsigned_digits(fields.at(0))) {
            continue;
        }
        if (fields.size() < 3 || fields.at(2) != "ok") {
            continue;
        }
        BlockState entry{};
        entry.block = int_from_field(fields.at(0));
        entry.g = int_from_field(fields.at(1));
        result.push_back(entry);
    }
    return result;
}

int state_blocks_count(const std::string& path) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return 0;
    }
    int count = 0;
    for (const std::string& line : split_lines(data)) {
        const std::vector<std::string> fields = split_fields(line);
        if (!fields.empty() && is_unsigned_digits(fields.at(0))) {
            ++count;
        }
    }
    return count;
}

int state_usable_count(const std::string& path) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return 0;
    }
    int count = 0;
    for (const std::string& line : split_lines(data)) {
        const std::vector<std::string> fields = split_fields(line);
        if (fields.empty() || !is_unsigned_digits(fields.at(0))) {
            continue;
        }
        if (fields.size() >= 3 && fields.at(2) == "ok") {
            ++count;
        }
    }
    return count;
}

void state_set(const std::string& path, int block, int g, const std::string& status) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return;
    }
    std::vector<std::string> out;
    const std::string replacement = std::to_string(block) + " " + std::to_string(g) + " " + status;
    for (const std::string& line : split_lines(data)) {
        const std::vector<std::string> fields = split_fields(line);
        bool matches = false;
        if (!fields.empty()) {
            int64_t value = 0;
            matches = parse_int64(fields.at(0), value) && value == static_cast<int64_t>(block);
        }
        if (matches) {
            out.push_back(replacement);
        } else {
            out.push_back(line);
        }
    }
    (void)write_file_atomic(path, join_lines(out));
}

void set_state_wan(const std::string& path, const std::string& wan) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return;
    }
    std::vector<std::string> out;
    const std::string replacement = "wan " + wan;
    for (const std::string& line : split_lines(data)) {
        const std::vector<std::string> fields = split_fields(line);
        if (!fields.empty() && fields.at(0) == "wan") {
            out.push_back(replacement);
        } else {
            out.push_back(line);
        }
    }
    (void)write_file_atomic(path, join_lines(out));
}

std::optional<int> ipmap_class(const std::string& path, const std::string& ip, int64_t now) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return std::nullopt;
    }
    std::optional<int> result;
    for (const std::string& line : split_lines(data)) {
        const std::vector<std::string> fields = split_fields(line);
        if (fields.size() < 3 || fields.at(0) != ip) {
            continue;
        }
        int64_t ts = 0;
        if (!parse_int64(fields.at(2), ts)) {
            continue;
        }
        if (!within_window(now, ts, 7200.0)) {
            continue;
        }
        int64_t cls = 0;
        if (!parse_int64(fields.at(1), cls)) {
            continue;
        }
        if (cls < static_cast<int64_t>(INT_MIN) || cls > static_cast<int64_t>(INT_MAX)) {
            continue;
        }
        result = static_cast<int>(cls);
    }
    return result;
}

void ipmap_append(const std::string& path, const std::string& ip, int cls, int64_t now) {
    const std::scoped_lock lock(state_mutex());
    append_line(path, ip + " " + std::to_string(cls) + " " + std::to_string(now) + "\n");
}

void ipmap_put(const std::string& path, const std::string& ip, int cls, int64_t now) {
    const std::scoped_lock lock(state_mutex());
    std::vector<std::string> out;
    std::string data;
    if (read_file(path, data)) {
        for (const std::string& line : split_lines(data)) {
            const std::vector<std::string> fields = split_fields(line);
            if (first_field(fields) != ip) {
                out.push_back(line);
            }
        }
    }
    out.push_back(ip + " " + std::to_string(cls) + " " + std::to_string(now));
    (void)write_file_atomic(path, join_lines(out));
}

void ipmap_drop(const std::string& path, const std::string& ip) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return;
    }
    const std::vector<std::string> lines = split_lines(data);
    bool found = false;
    for (const std::string& line : lines) {
        const std::vector<std::string> fields = split_fields(line);
        if (first_field(fields) == ip) {
            found = true;
            break;
        }
    }
    if (!found) {
        return;
    }
    std::vector<std::string> out;
    for (const std::string& line : lines) {
        const std::vector<std::string> fields = split_fields(line);
        if (first_field(fields) != ip) {
            out.push_back(line);
        }
    }
    (void)write_file_atomic(path, join_lines(out));
}

std::string ref_ip(const std::string& path, int cls, int64_t now) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return {};
    }
    std::string best_ip;
    int64_t best_ts = 0;
    bool have_best = false;
    for (const std::string& line : split_lines(data)) {
        const std::vector<std::string> fields = split_fields(line);
        if (fields.size() < 3) {
            continue;
        }
        int64_t row_class = 0;
        if (!parse_int64(fields.at(1), row_class) || row_class != static_cast<int64_t>(cls)) {
            continue;
        }
        int64_t ts = 0;
        if (!parse_int64(fields.at(2), ts)) {
            continue;
        }
        if (!within_window(now, ts, 7200.0)) {
            continue;
        }
        if (!have_best || ts >= best_ts) {
            best_ip = fields.at(0);
            best_ts = ts;
            have_best = true;
        }
    }
    if (best_ip.empty()) {
        return {};
    }
    return best_ip;
}

void ipmap_prune(const std::string& path, int64_t now) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return;
    }
    const std::vector<std::string> lines = split_lines(data);
    std::vector<PruneRow> rows;
    rows.reserve(lines.size());
    std::vector<std::string> seen;
    seen.reserve(lines.size());
    std::size_t need = 0;
    for (const std::string& line : lines) {
        const std::vector<std::string> fields = split_fields(line);
        if (fields.size() < 3) {
            continue;
        }
        int64_t ts = 0;
        if (!parse_int64(fields.at(2), ts)) {
            continue;
        }
        PruneRow row;
        row.ip = fields.at(0);
        row.cls = fields.at(1);
        row.ts = ts;
        rows.push_back(row);
        if (!within_window(now, ts, 7200.0)) {
            ++need;
        }
        const auto seen_it = std::ranges::find(seen, row.ip);
        if (seen_it == seen.end()) {
            seen.push_back(row.ip);
        } else {
            ++need;
        }
    }
    if (need == 0) {
        return;
    }
    std::vector<PruneRow> kept;
    kept.reserve(rows.size());
    for (const PruneRow& row : rows) {
        if (!within_window(now, row.ts, 7200.0)) {
            continue;
        }
        std::size_t found = kept.size();
        for (std::size_t i = 0; i < kept.size(); ++i) {
            if (kept.at(i).ip == row.ip) {
                found = i;
                break;
            }
        }
        if (found == kept.size()) {
            kept.push_back(row);
            continue;
        }
        PruneRow& existing = kept.at(found);
        if (row.ts > existing.ts) {
            existing.cls = row.cls;
            existing.ts = row.ts;
        }
    }
    std::vector<std::string> out;
    out.reserve(kept.size());
    for (const PruneRow& row : kept) {
        out.push_back(row.ip + " " + row.cls + " " + std::to_string(row.ts));
    }
    (void)write_file_atomic(path, join_lines(out));
}

std::vector<std::string> bad_hold_ips(const std::string& path, int64_t now) {
    const std::scoped_lock lock(state_mutex());
    std::vector<std::string> held;
    std::string data;
    if (!read_file(path, data)) {
        return held;
    }
    for (const std::string& line : split_lines(data)) {
        const std::vector<std::string> fields = split_fields(line);
        if (fields.size() < 2) {
            continue;
        }
        int64_t ts = 0;
        if (!parse_int64(fields.at(1), ts)) {
            continue;
        }
        const double age = elapsed_seconds(now, ts);
        // Short backoff before retrying a failed classification; a 60 s hold
        // kept yt4 dropping client SYNs after a transient probe timeout.
        if (age < 0.0 || age >= kBadRetryBackoffSeconds) {
            continue;
        }
        if (std::ranges::find(held, fields.at(0)) == held.end()) {
            held.push_back(fields.at(0));
        }
    }
    return held;
}

bool bad_strike(const std::string& path, const std::string& ip, int64_t now) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    const bool exists = read_file(path, data);
    bool found = false;
    double found_age = 0.0;
    if (exists) {
        for (const std::string& line : split_lines(data)) {
            const std::vector<std::string> fields = split_fields(line);
            if (fields.size() < 2 || fields.at(0) != ip) {
                continue;
            }
            int64_t ts = 0;
            if (!parse_int64(fields.at(1), ts)) {
                continue;
            }
            const double age = elapsed_seconds(now, ts);
            if (age >= 0.0 && age < 600.0) {
                found = true;
                found_age = age;
                break;
            }
        }
    }
    if (found) {
        if (found_age < kBadRetryBackoffSeconds) {
            return false;
        }
        std::vector<std::string> out;
        for (const std::string& line : split_lines(data)) {
            const std::vector<std::string> fields = split_fields(line);
            if (first_field(fields) != ip) {
                out.push_back(line);
            }
        }
        (void)write_file_atomic(path, join_lines(out));
        return true;
    }
    append_line(path, ip + " " + std::to_string(now) + "\n");
    std::string after;
    if (!read_file(path, after)) {
        return false;
    }
    const double cutoff = static_cast<double>(now) - 600.0;
    std::vector<std::string> out;
    for (const std::string& line : split_lines(after)) {
        const std::vector<std::string> fields = split_fields(line);
        if (fields.size() < 2) {
            continue;
        }
        int64_t ts = 0;
        if (!parse_int64(fields.at(1), ts)) {
            continue;
        }
        if (static_cast<double>(ts) > cutoff) {
            out.push_back(line);
        }
    }
    (void)write_file_atomic(path, join_lines(out));
    return false;
}

void bad_clear(const std::string& path, const std::string& ip) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return;
    }
    std::vector<std::string> out;
    bool changed = false;
    for (const std::string& line : split_lines(data)) {
        const std::vector<std::string> fields = split_fields(line);
        if (first_field(fields) == ip) {
            changed = true;
            continue;
        }
        out.push_back(line);
    }
    if (changed) {
        (void)write_file_atomic(path, join_lines(out));
    }
}

std::string frontend_current(const std::string& path) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return {};
    }
    return first_whitespace_token(data);
}

int frontend_fails(const std::string& path) {
    const std::scoped_lock lock(state_mutex());
    std::string data;
    if (!read_file(path, data)) {
        return 0;
    }
    const std::string token = first_whitespace_token(data);
    if (!is_unsigned_digits(token)) {
        return 0;
    }
    int64_t value = 0;
    if (!parse_int64(token, value)) {
        return 0;
    }
    if (value < 0 || value > static_cast<int64_t>(INT_MAX)) {
        return 0;
    }
    return static_cast<int>(value);
}

void frontend_set_fails(const std::string& path, int fails) {
    const std::scoped_lock lock(state_mutex());
    (void)write_file_atomic(path, std::to_string(fails) + "\n");
}

std::string
transform_dnsmasq_conf(const std::string& existing, const std::string& ip, const Config& cfg) {
    std::string out;
    bool skip = false;
    for (const std::string& line : split_lines(existing)) {
        if (line == cfg.frontend_begin) {
            skip = true;
            continue;
        }
        if (skip) {
            if (line == cfg.frontend_end) {
                skip = false;
            }
            continue;
        }
        if (matches_address_line(line, cfg)) {
            continue;
        }
        if (matches_conf_file_line(line)) {
            continue;
        }
        out += line;
        out += '\n';
    }
    out += cfg.frontend_begin;
    out += '\n';
    for (const std::string& host : cfg.frontend_hosts) {
        out += "address=/";
        out += host;
        out += '/';
        out += ip;
        out += '\n';
    }
    out += cfg.frontend_end;
    out += '\n';
    return out;
}

std::string strip_dnsmasq_conf(const std::string& existing, const Config& cfg) {
    const std::string configured_yt4 = "inet#" + cfg.table + "#yt4";
    const std::string configured_ytui = "inet#" + cfg.table + "#ytui";
    std::string out;
    bool skip = false;
    for (const std::string& line : split_lines(existing)) {
        if (line == cfg.frontend_begin) {
            skip = true;
            continue;
        }
        if (skip) {
            if (line == cfg.frontend_end) {
                skip = false;
            }
            continue;
        }
        if (line.find("inet#ytsteer#yt4") != std::string::npos
            || line.find("inet#ytsteer#ytui") != std::string::npos
            || line.find(configured_yt4) != std::string::npos
            || line.find(configured_ytui) != std::string::npos) {
            continue;
        }
        if (matches_address_line(line, cfg)) {
            continue;
        }
        if (matches_conf_file_line(line)) {
            continue;
        }
        out += line;
        out += '\n';
    }
    return out;
}

}  // namespace ytsteer
