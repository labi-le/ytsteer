#include "core.hpp"
#include "engine.hpp"
#include "frontend.hpp"
#include "net.hpp"
#include "state.hpp"

#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <netinet/in.h>
#include <optional>
#include <sstream>
#include <stdlib.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <system_error>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

using namespace std::literals::string_literals;

namespace {

struct TestContext {
    int checks = 0;
    int failures = 0;
};

std::string quote_string(const std::string& value) {
    std::string out = "\"";
    for (const char ch : value) {
        switch (ch) {
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\t':
                out += "\\t";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '"':
                out += "\\\"";
                break;
            default:
                out += ch;
                break;
        }
    }
    out += '"';
    return out;
}

std::string show_value(const std::string& value) {
    return quote_string(value);
}

std::string show_value(char value) {
    return std::string("'") + value + "'";
}

std::string show_value(bool value) {
    return value ? "true"s : "false"s;
}

template <std::size_t N>
std::string show_value(const char (&value)[N]) {
    return quote_string(std::string(value, N - 1));
}

template <typename T>
std::string show_value(const T& value) {
    std::ostringstream out;
    out << value;
    return out.str();
}

template <typename T>
std::string show_value(const std::vector<T>& values) {
    std::string out = "[";
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i > 0) {
            out += ", ";
        }
        out += show_value(values[i]);
    }
    out += "]";
    return out;
}

template <typename A, typename B>
void check_eq(TestContext& ctx,
              const char* file,
              int line,
              const char* left_expr,
              const char* right_expr,
              const A& left,
              const B& right) {
    ++ctx.checks;
    if (!(left == right)) {
        ++ctx.failures;
        std::cerr << file << ':' << line << ": CHECK_EQ(" << left_expr << ", " << right_expr
                  << ") failed: got " << show_value(left) << ", want " << show_value(right)
                  << '\n';
    }
}

#define CHECK(cond)                                                                     \
    do {                                                                                \
        ++ctx.checks;                                                                   \
        if (!(cond)) {                                                                  \
            ++ctx.failures;                                                             \
            std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK(" #cond ") failed\n"; \
        }                                                                               \
    } while (0)

#define CHECK_EQ(left, right) \
    check_eq(ctx, __FILE__, __LINE__, #left, #right, (left), (right))

class TempDir {
public:
    TempDir() {
        char templ[] = "/tmp/ytsteer-unit-XXXXXX";
        char* made = ::mkdtemp(templ);
        if (made == nullptr) {
            std::cerr << "mkdtemp failed\n";
            std::exit(1);
        }
        path_ = made;
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const std::string& path() const {
        return path_;
    }

    std::string file(const std::string& name) const {
        return path_ + '/' + name;
    }

private:
    std::string path_;
};

class FakeCurlClient : public ytsteer::CurlClient {
public:
    enum class Mode {
        Timeout,
        Unavailable,
        Bit0Ok,
        Bit1Ok,
        TimeoutThenBit0Ok,
        TimeoutThenBit1Ok,
    };
    explicit FakeCurlClient(Mode mode) : mode_(mode) {}

    ytsteer::ProbeOutcome probe(const ytsteer::Config&,
                                const std::string&,
                                int local_port,
                                double,
                                const std::atomic<bool>* = nullptr) const override {
        const int call = calls_.fetch_add(1) + 1;
        {
            const std::scoped_lock lock(ports_mutex_);
            ports_.push_back(local_port);
        }
        Mode mode = mode_;
        if ((mode_ == Mode::TimeoutThenBit0Ok || mode_ == Mode::TimeoutThenBit1Ok) && call > 2) {
            mode = mode_ == Mode::TimeoutThenBit0Ok ? Mode::Bit0Ok : Mode::Bit1Ok;
        }
        ytsteer::ProbeOutcome outcome;
        const int bit = ((local_port - 51200) % 8) < 4 ? 0 : 1;
        const bool ok = (mode == Mode::Bit0Ok && bit == 0)
                        || (mode == Mode::Bit1Ok && bit == 1);
        if (ok) {
            outcome.http_code = "200";
        } else {
            outcome.http_code = "000";
            outcome.exit_code = mode == Mode::Unavailable ? 7 : 28;
        }
        return outcome;
    }

    [[nodiscard]] int calls() const {
        return calls_.load();
    }

    [[nodiscard]] std::vector<int> ports() const {
        const std::scoped_lock lock(ports_mutex_);
        return ports_;
    }

private:
    Mode mode_;
    mutable std::atomic<int> calls_{0};
    mutable std::mutex ports_mutex_;
    mutable std::vector<int> ports_;
};

bool path_exists(const std::string& path) {
    struct stat st {};
    return ::stat(path.c_str(), &st) == 0;
}

std::string read_text(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return {};
    }
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

void write_text(const std::string& path, const std::string& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

std::vector<std::string> split_lines_for_test(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) {
            lines.push_back(text.substr(pos));
            break;
        }
        lines.push_back(text.substr(pos, nl - pos));
        pos = nl + 1;
    }
    return lines;
}

std::vector<std::string> sorted_lines(const std::string& text) {
    std::vector<std::string> lines = split_lines_for_test(text);
    std::sort(lines.begin(), lines.end());
    return lines;
}

void make_executable(const TestContext& ctx, const std::string& path) {
    (void)ctx;
    if (::chmod(path.c_str(), static_cast<mode_t>(0755)) != 0) {
        std::cerr << "chmod failed for " << path << '\n';
    }
}

std::string frontend_block(const std::string& ip) {
    std::string out = "# ytsteer-frontend begin\n";
    out += "address=/youtube.com/" + ip + "\n";
    out += "address=/youtubei.googleapis.com/" + ip + "\n";
    out += "address=/youtube.googleapis.com/" + ip + "\n";
    out += "address=/youtubeembeddedplayer.googleapis.com/" + ip + "\n";
    out += "address=/jnn-pa.googleapis.com/" + ip + "\n";
    out += "# ytsteer-frontend end\n";
    return out;
}

class EnvRestore {
public:
    explicit EnvRestore(const std::vector<std::string>& names) {
        for (const std::string& name : names) {
            Entry entry;
            entry.name = name;
            const char* value = std::getenv(name.c_str());
            if (value != nullptr) {
                entry.had = true;
                entry.value = value;
            }
            entries_.push_back(std::move(entry));
        }
    }

    ~EnvRestore() {
        for (const Entry& entry : entries_) {
            if (entry.had) {
                (void)::setenv(entry.name.c_str(), entry.value.c_str(), 1);
            } else {
                (void)::unsetenv(entry.name.c_str());
            }
        }
    }

    EnvRestore(const EnvRestore&) = delete;
    EnvRestore& operator=(const EnvRestore&) = delete;

    void unset_all() {
        for (const Entry& entry : entries_) {
            (void)::unsetenv(entry.name.c_str());
        }
    }

    void unset(const std::string& name) {
        (void)::unsetenv(name.c_str());
    }

    void set(const std::string& name, const std::string& value) {
        (void)::setenv(name.c_str(), value.c_str(), 1);
    }

private:
    struct Entry {
        std::string name;
        bool had = false;
        std::string value;
    };

    std::vector<Entry> entries_;
};

void test_state_helpers(TestContext& ctx) {
    TempDir dir;
    const std::string state = dir.file("state");

    CHECK_EQ(ytsteer::state_wan(state), ""s);
    CHECK_EQ(ytsteer::state_blocks_count(state), 0);
    CHECK_EQ(ytsteer::state_usable_count(state), 0);
    CHECK(ytsteer::state_usable(state).empty());
    CHECK(!ytsteer::state_g(state, 51200).has_value());
    CHECK(!ytsteer::state_status(state, 51200).has_value());

    write_text(state,
               "wan 203.0.113.10\n"
               "ts 1700000000\n"
               "51200 0 ok\n"
               "51264 1 down\n"
               "51264x 0 ok\n"
               "51328 1 ok extra\n"
               "51520\n"
               "foo 2 ok\n");

    CHECK_EQ(ytsteer::state_wan(state), "203.0.113.10"s);
    const auto g0 = ytsteer::state_g(state, 51200);
    CHECK(g0.has_value());
    if (g0.has_value()) {
        CHECK_EQ(*g0, "0"s);
    }
    const auto st0 = ytsteer::state_status(state, 51200);
    CHECK(st0.has_value());
    if (st0.has_value()) {
        CHECK_EQ(*st0, "ok"s);
    }
    const auto g1 = ytsteer::state_g(state, 51264);
    CHECK(g1.has_value());
    if (g1.has_value()) {
        CHECK_EQ(*g1, "1"s);
    }
    const auto st1 = ytsteer::state_status(state, 51264);
    CHECK(st1.has_value());
    if (st1.has_value()) {
        CHECK_EQ(*st1, "down"s);
    }
    CHECK(!ytsteer::state_g(state, 99999).has_value());
    CHECK(!ytsteer::state_status(state, 99999).has_value());
    CHECK(!ytsteer::state_g(state, 51520).has_value());
    CHECK(!ytsteer::state_status(state, 51520).has_value());

    CHECK_EQ(ytsteer::state_blocks_count(state), 4);
    CHECK_EQ(ytsteer::state_usable_count(state), 2);
    const std::vector<ytsteer::BlockState> usable = ytsteer::state_usable(state);
    CHECK_EQ(static_cast<int>(usable.size()), 2);
    if (usable.size() == 2) {
        CHECK_EQ(usable[0].block, 51200);
        CHECK_EQ(usable[0].g, 0);
        CHECK_EQ(usable[1].block, 51328);
        CHECK_EQ(usable[1].g, 1);
    }

    ytsteer::state_set(state, 51264, 0, "ok");
    CHECK_EQ(read_text(state),
             "wan 203.0.113.10\n"
             "ts 1700000000\n"
             "51200 0 ok\n"
             "51264 0 ok\n"
             "51264x 0 ok\n"
             "51328 1 ok extra\n"
             "51520\n"
             "foo 2 ok\n");

    const std::string unchanged = read_text(state);
    ytsteer::state_set(state, 99999, 1, "ok");
    CHECK_EQ(read_text(state), unchanged);

    ytsteer::set_state_wan(state, "192.0.2.50");
    CHECK_EQ(ytsteer::state_wan(state), "192.0.2.50"s);
    CHECK(read_text(state).rfind("wan 192.0.2.50\n", 0) == 0);
    const auto g_after = ytsteer::state_g(state, 51264);
    CHECK(g_after.has_value());
    if (g_after.has_value()) {
        CHECK_EQ(*g_after, "0"s);
    }

    const std::string missing = dir.file("missing-state");
    ytsteer::state_set(missing, 51200, 0, "ok");
    CHECK(!path_exists(missing));
    ytsteer::set_state_wan(missing, "192.0.2.51");
    CHECK(!path_exists(missing));
}

void test_ipmap(TestContext& ctx) {
    TempDir dir;

    const std::string append_path = dir.file("append.ipmap");
    ytsteer::ipmap_append(append_path, "192.0.2.1", 0, 1000);
    ytsteer::ipmap_append(append_path, "192.0.2.2", 1, 2000);
    CHECK_EQ(read_text(append_path), "192.0.2.1 0 1000\n192.0.2.2 1 2000\n"s);

    const std::string class_path = dir.file("class.ipmap");
    write_text(class_path,
               "192.0.2.7 0 1000\n"
               "192.0.2.8 1 9000\n"
               "192.0.2.7 1 2000\n"
               "badline\n");
    const auto cls_a = ytsteer::ipmap_class(class_path, "192.0.2.7", 9100);
    CHECK(cls_a.has_value());
    if (cls_a.has_value()) {
        CHECK_EQ(*cls_a, 1);
    }
    const auto cls_b = ytsteer::ipmap_class(class_path, "192.0.2.7", 9199);
    CHECK(cls_b.has_value());
    if (cls_b.has_value()) {
        CHECK_EQ(*cls_b, 1);
    }
    CHECK(!ytsteer::ipmap_class(class_path, "192.0.2.7", 9200).has_value());
    const auto cls_c = ytsteer::ipmap_class(class_path, "192.0.2.8", 9000 + 7199);
    CHECK(cls_c.has_value());
    if (cls_c.has_value()) {
        CHECK_EQ(*cls_c, 1);
    }
    CHECK(!ytsteer::ipmap_class(class_path, "192.0.2.8", 9000 + 7200).has_value());
    CHECK(!ytsteer::ipmap_class(class_path, "192.0.2.99", 9100).has_value());
    CHECK(!ytsteer::ipmap_class(dir.file("missing.ipmap"), "192.0.2.1", 9100).has_value());

    const std::string ref_path = dir.file("ref.ipmap");
    write_text(ref_path,
               "10.0.0.1 0 5000\n"
               "10.0.0.2 0 7000\n"
               "10.0.0.3 0 7000\n"
               "10.0.0.4 1 9000\n"
               "10.0.0.5 0 2799\n"
               "10.0.0.6 2 x\n");
    CHECK_EQ(ytsteer::ref_ip(ref_path, 0, 10000), "10.0.0.3"s);
    CHECK_EQ(ytsteer::ref_ip(ref_path, 1, 10000), "10.0.0.4"s);
    CHECK_EQ(ytsteer::ref_ip(ref_path, 2, 10000), ""s);
    CHECK_EQ(ytsteer::ref_ip(ref_path, 0, 14200), ""s);
    CHECK_EQ(ytsteer::ref_ip(ref_path, 1, 14200), "10.0.0.4"s);
    CHECK_EQ(ytsteer::ref_ip(dir.file("missing-ref.ipmap"), 0, 10000), ""s);

    const std::string put_path = dir.file("put.ipmap");
    write_text(put_path,
               "10.0.0.1 0 100\n"
               "10.0.0.10 1 150\n"
               "10.0.0.1 1 200\n");
    ytsteer::ipmap_put(put_path, "10.0.0.1", 0, 400);
    CHECK_EQ(read_text(put_path), "10.0.0.10 1 150\n10.0.0.1 0 400\n"s);

    const std::string drop_path = dir.file("drop.ipmap");
    write_text(drop_path,
               "10.0.0.1 0 100\n"
               "10.0.0.10 1 150\n"
               "10.0.0.1 1 200\n");
    ytsteer::ipmap_drop(drop_path, "10.0.0.1");
    CHECK_EQ(read_text(drop_path), "10.0.0.10 1 150\n"s);

    const std::string drop_missing = dir.file("drop-missing.ipmap");
    CHECK(!path_exists(drop_missing));
    ytsteer::ipmap_drop(drop_missing, "192.0.2.1");
    CHECK(!path_exists(drop_missing));

    const std::string prune_path = dir.file("prune.ipmap");
    write_text(prune_path,
               "1.1.1.1 0 100000\n"
               "1.1.1.1 1 99000\n"
               "2.2.2.2 0 92800\n"
               "3.3.3.3 0 95000\n"
               "3.3.3.3 1 97000\n"
               "4.4.4.4 0 92799\n"
               "4.4.4.4 1 93000\n"
               "5.5.5.5 0 100001\n"
               "badline\n"
               "6.6.6.6 x 100000\n"
               "7.7.7.7 0 notnum\n");
    ytsteer::ipmap_prune(prune_path, 100000);
    CHECK(path_exists(prune_path));
    CHECK_EQ(sorted_lines(read_text(prune_path)),
             sorted_lines("1.1.1.1 0 100000\n"
                          "3.3.3.3 1 97000\n"
                          "4.4.4.4 1 93000\n"
                          "5.5.5.5 0 100001\n"
                          "6.6.6.6 x 100000\n"));

    const std::string clean_path = dir.file("prune-clean.ipmap");
    const std::string clean_content = "1.1.1.1 0 100000\n2.2.2.2 1 99999"s;
    write_text(clean_path, clean_content);
    ytsteer::ipmap_prune(clean_path, 100000);
    CHECK_EQ(read_text(clean_path), clean_content);

    const std::string expired_path = dir.file("prune-expired.ipmap");
    write_text(expired_path, "8.8.8.8 0 100\n");
    ytsteer::ipmap_prune(expired_path, 100000);
    CHECK(path_exists(expired_path));
    CHECK_EQ(read_text(expired_path), ""s);
}

void test_bad_strike(TestContext& ctx) {
    TempDir dir;

    const std::string missing = dir.file("bad-missing");
    CHECK(!path_exists(missing));
    CHECK_EQ(ytsteer::bad_strike(missing, "203.0.113.5", 12345), false);
    CHECK(path_exists(missing));
    CHECK_EQ(read_text(missing), "203.0.113.5 12345\n"s);

    const std::string fresh_path = dir.file("bad-fresh");
    const std::string fresh_content = "198.51.100.1 99\n198.51.100.2 0\n";
    write_text(fresh_path, fresh_content);
    CHECK_EQ(ytsteer::bad_strike(fresh_path, "198.51.100.1", 100), false);
    CHECK_EQ(read_text(fresh_path), fresh_content);

    const std::string backoff_path = dir.file("bad-backoff");
    write_text(backoff_path,
               "198.51.100.1 98\n"
               "198.51.100.2 90\n"
               "198.51.100.1 90\n");
    CHECK_EQ(ytsteer::bad_strike(backoff_path, "198.51.100.1", 100), true);
    CHECK_EQ(read_text(backoff_path), "198.51.100.2 90\n"s);

    const std::string almost_sixhundred_path = dir.file("bad-599");
    write_text(almost_sixhundred_path, "192.0.2.9 401\n192.0.2.10 0\n");
    CHECK_EQ(ytsteer::bad_strike(almost_sixhundred_path, "192.0.2.9", 1000), true);
    CHECK_EQ(read_text(almost_sixhundred_path), "192.0.2.10 0\n"s);

    const std::string sixhundred_path = dir.file("bad-600");
    write_text(sixhundred_path,
               "198.51.100.1 400\n"
               "198.51.100.2 401\n"
               "198.51.100.3 390\n"
               "198.51.100.4 400\n"
               "badline\n"
               "198.51.100.5 500\n");
    CHECK_EQ(ytsteer::bad_strike(sixhundred_path, "198.51.100.1", 1000), false);
    CHECK_EQ(read_text(sixhundred_path),
             "198.51.100.2 401\n"
             "198.51.100.5 500\n"
             "198.51.100.1 1000\n");
}

void test_bad_clear(TestContext& ctx) {
    TempDir dir;

    const std::string missing = dir.file("bad-clear-missing");
    ytsteer::bad_clear(missing, "203.0.113.5");
    CHECK(!path_exists(missing));

    const std::string path = dir.file("bad-clear");
    write_text(path, "198.51.100.1 41\n198.51.100.2 40\n");
    ytsteer::bad_clear(path, "198.51.100.1");
    CHECK_EQ(read_text(path), "198.51.100.2 40\n"s);
    ytsteer::bad_clear(path, "198.51.100.9");
    CHECK_EQ(read_text(path), "198.51.100.2 40\n"s);
}

void test_bad_hold_ips(TestContext& ctx) {
    TempDir dir;

    CHECK(ytsteer::bad_hold_ips(dir.file("missing"), 100).empty());

    const std::string path = dir.file("bad-hold");
    write_text(path,
               "198.51.100.1 99\n"
               "198.51.100.2 97\n"
               "198.51.100.3 100\n"
               "198.51.100.4 101\n"
               "badline\n"
               "198.51.100.5 x\n"
               "198.51.100.1 98\n");
    const std::vector<std::string> held = ytsteer::bad_hold_ips(path, 100);
    CHECK_EQ(held.size(), static_cast<std::size_t>(2));
    if (held.size() == static_cast<std::size_t>(2)) {
        CHECK_EQ(held[0], "198.51.100.1");
        CHECK_EQ(held[1], "198.51.100.3");
    }
    CHECK(ytsteer::bad_hold_ips(path, 103).empty());
}

void test_frontend_state(TestContext& ctx) {
    TempDir dir;
    const std::string current_path = dir.file("frontend");
    CHECK_EQ(ytsteer::frontend_current(current_path), ""s);

    write_text(current_path, "\n   \n\t 203.0.113.44 extra\n198.51.100.1\n");
    CHECK_EQ(ytsteer::frontend_current(current_path), "203.0.113.44"s);

    write_text(current_path, "  \r\n\t\r\n");
    CHECK_EQ(ytsteer::frontend_current(current_path), ""s);

    write_text(current_path, "198.51.100.9\r\n");
    CHECK_EQ(ytsteer::frontend_current(current_path), "198.51.100.9"s);

    const std::string fails_path = dir.file("fails");
    CHECK_EQ(ytsteer::frontend_fails(fails_path), 0);

    write_text(fails_path, "2\n");
    CHECK_EQ(ytsteer::frontend_fails(fails_path), 2);

    write_text(fails_path, "  \n 17 trailing\n");
    CHECK_EQ(ytsteer::frontend_fails(fails_path), 17);

    write_text(fails_path, "abc\n");
    CHECK_EQ(ytsteer::frontend_fails(fails_path), 0);

    write_text(fails_path, "-1\n");
    CHECK_EQ(ytsteer::frontend_fails(fails_path), 0);

    write_text(fails_path, "3x\n");
    CHECK_EQ(ytsteer::frontend_fails(fails_path), 0);

    write_text(fails_path, "");
    CHECK_EQ(ytsteer::frontend_fails(fails_path), 0);

    ytsteer::frontend_set_fails(fails_path, 0);
    CHECK_EQ(read_text(fails_path), "0\n"s);
    ytsteer::frontend_set_fails(fails_path, 37);
    CHECK_EQ(read_text(fails_path), "37\n"s);
    CHECK_EQ(ytsteer::frontend_fails(fails_path), 37);
}

void test_dnsmasq_transform(TestContext& ctx) {
    const ytsteer::Config cfg;

    const std::string existing =
        "# keep\n"
        "server=10.0.0.53\n"
        "# ytsteer-frontend begin\n"
        "address=/youtube.com/192.0.2.99\n"
        "junk inside marked block\n"
        "# ytsteer-frontend end\n"
        "address=/youtube.com/192.0.2.1\n"
        "address=/youtubei.googleapis.com/192.0.2.1\n"
        "address=/youtube.googleapis.com/192.0.2.1\n"
        "address=/youtubeembeddedplayer.googleapis.com/192.0.2.1\n"
        "address=/jnn-pa.googleapis.com/192.0.2.1\n"
        "address=/youtube.com.example/192.0.2.1\n"
        "address=/youtube.com/192.0.2.2\n"
        "conf-file=/etc/ytsteer-frontend.conf\n"
        "conf-file=/tmp/ytsteer-frontend.conf\n"
        "conf-file=/etc/dnsmasq-other.conf\n";

    const std::string expected_transform =
        std::string("# keep\n"
                    "server=10.0.0.53\n"
                    "address=/youtube.com.example/192.0.2.1\n"
                    "conf-file=/etc/dnsmasq-other.conf\n")
        + frontend_block("203.0.113.20");
    CHECK_EQ(ytsteer::transform_dnsmasq_conf(existing, "203.0.113.20", cfg), expected_transform);

    CHECK_EQ(ytsteer::transform_dnsmasq_conf("server=1.1.1.1", "203.0.113.20", cfg),
             "server=1.1.1.1\n"s + frontend_block("203.0.113.20"));

    const std::string unclosed =
        "server=1.1.1.1\n"
        "# ytsteer-frontend begin\n"
        "address=/junk/192.0.2.1\n";
    CHECK_EQ(ytsteer::transform_dnsmasq_conf(unclosed, "203.0.113.20", cfg),
             "server=1.1.1.1\n"s + frontend_block("203.0.113.20"));

    CHECK_EQ(ytsteer::transform_dnsmasq_conf("", "203.0.113.20", cfg),
             frontend_block("203.0.113.20"));

    const std::string strip_input =
        "server=10.0.0.53\n"
        "address=/youtube.com/192.0.2.1\n"
        "address=/youtubei.googleapis.com/192.0.2.1\n"
        "address=/youtube.googleapis.com/192.0.2.1\n"
        "address=/youtubeembeddedplayer.googleapis.com/192.0.2.1\n"
        "address=/jnn-pa.googleapis.com/192.0.2.1\n"
        "address=/youtube.com.example/192.0.2.1\n"
        "address=/other.example/192.0.2.1\n"
        "conf-file=/etc/ytsteer-frontend.conf\n"
        "conf-file=/etc/other.conf\n"
        "nftset=/example.com/4#inet#ytsteer#yt4\n"
        "nftset=/example.com/4#inet#ytsteer#ytui\n"
        "# ytsteer-frontend begin\n"
        "address=/junk/192.0.2.1\n"
        "# ytsteer-frontend end\n"
        "server=10.0.0.54\n";
    CHECK_EQ(ytsteer::strip_dnsmasq_conf(strip_input, cfg),
             "server=10.0.0.53\n"
             "address=/youtube.com.example/192.0.2.1\n"
             "address=/other.example/192.0.2.1\n"
             "conf-file=/etc/other.conf\n"
             "server=10.0.0.54\n");

    CHECK_EQ(ytsteer::strip_dnsmasq_conf("a=1\n# ytsteer-frontend begin\nb=2\n", cfg),
             "a=1\n"s);
}

void test_score_probe(TestContext& ctx) {
    CHECK_EQ(ytsteer::Engine::score_probe("", 45), 'r');
    CHECK_EQ(ytsteer::Engine::score_probe("200", 45), 'r');
    CHECK_EQ(ytsteer::Engine::score_probe("000", 45), 'r');
    CHECK_EQ(ytsteer::Engine::score_probe("000", 28), '0');
    CHECK_EQ(ytsteer::Engine::score_probe("", 28), '0');
    CHECK_EQ(ytsteer::Engine::score_probe("000", 35), '1');
    CHECK_EQ(ytsteer::Engine::score_probe("000", 52), '1');
    CHECK_EQ(ytsteer::Engine::score_probe("000", 56), '1');
    CHECK_EQ(ytsteer::Engine::score_probe("", 35), '1');
    CHECK_EQ(ytsteer::Engine::score_probe("", 52), '1');
    CHECK_EQ(ytsteer::Engine::score_probe("", 56), '1');
    CHECK_EQ(ytsteer::Engine::score_probe("000", 0), 'u');
    CHECK_EQ(ytsteer::Engine::score_probe("000", 7), 'u');
    CHECK_EQ(ytsteer::Engine::score_probe("000", 42), 'u');
    CHECK_EQ(ytsteer::Engine::score_probe("", 0), 'u');
    CHECK_EQ(ytsteer::Engine::score_probe("", 7), 'u');
    CHECK_EQ(ytsteer::Engine::score_probe("200", 0), '1');
    CHECK_EQ(ytsteer::Engine::score_probe("204", 0), '1');
    CHECK_EQ(ytsteer::Engine::score_probe("301", 7), '1');
    CHECK_EQ(ytsteer::Engine::score_probe("404", 28), '1');
    CHECK_EQ(ytsteer::Engine::score_probe("000", 1), 'u');
}

void test_classify_result(TestContext& ctx) {
    CHECK_EQ(ytsteer::Engine::classify_result('0', '0', 0), "bad");
    CHECK_EQ(ytsteer::Engine::classify_result('0', '0', 1), "bad");
    CHECK_EQ(ytsteer::Engine::classify_result('0', 'u', 0), "u");
    CHECK_EQ(ytsteer::Engine::classify_result('u', '0', 0), "u");
    CHECK_EQ(ytsteer::Engine::classify_result('u', 'u', 0), "u");
    CHECK_EQ(ytsteer::Engine::classify_result('1', '1', 0), "0");
    CHECK_EQ(ytsteer::Engine::classify_result('1', '0', 0), "0");
    CHECK_EQ(ytsteer::Engine::classify_result('1', '0', 1), "1");
    CHECK_EQ(ytsteer::Engine::classify_result('1', 'u', 0), "0");
    CHECK_EQ(ytsteer::Engine::classify_result('0', '1', 0), "1");
    CHECK_EQ(ytsteer::Engine::classify_result('0', '1', 1), "0");
    CHECK_EQ(ytsteer::Engine::classify_result('u', '1', 1), "0");
    CHECK_EQ(ytsteer::Engine::classify_result('1', '1', 1), "1");
}

void test_engine_classify(TestContext& ctx) {
    TempDir dir;
    ytsteer::Config cfg;
    cfg.state_path = dir.file("state");
    cfg.ipmap_path = dir.file("ipmap");
    cfg.bad_path = dir.file("bad");
    cfg.log_path = dir.file("log");
    cfg.tmp_dir = dir.path();
    cfg.pending_path = dir.file("pending");
    cfg.frontend_state_path = dir.file("frontend");
    cfg.frontend_fails_path = dir.file("frontend.fails");
    cfg.dnsmasq_conf_path = dir.file("dnsmasq.conf");
    cfg.nft_bin = dir.file("missing-nft");
    cfg.classify_timeout = 0.05;
    write_text(cfg.state_path,
               "wan 203.0.113.7\n"
               "ts 1700000000\n"
               "51200 0 ok\n");

    ytsteer::Logger log(cfg.log_path);
    ytsteer::Nft nft(cfg);
    const auto classify = [&](FakeCurlClient& curl) {
        ytsteer::Frontend frontend(cfg, log, nft, curl);
        ytsteer::Engine engine(cfg, log, nft, curl, frontend);
        return engine.classify_ip("192.0.2.1");
    };

    FakeCurlClient timeout_curl(FakeCurlClient::Mode::Timeout);
    CHECK_EQ(classify(timeout_curl), "bad");
    CHECK(timeout_curl.calls() >= 4);

    FakeCurlClient transient0_curl(FakeCurlClient::Mode::TimeoutThenBit0Ok);
    CHECK_EQ(classify(transient0_curl), "0");
    CHECK(transient0_curl.calls() >= 3);
    std::vector<int> ports = transient0_curl.ports();
    std::sort(ports.begin(), ports.end());
    ports.erase(std::unique(ports.begin(), ports.end()), ports.end());
    CHECK(ports.size() >= static_cast<std::size_t>(3));

    FakeCurlClient transient1_curl(FakeCurlClient::Mode::TimeoutThenBit1Ok);
    CHECK_EQ(classify(transient1_curl), "1");
    CHECK(transient1_curl.calls() >= 3);

    FakeCurlClient unavailable_curl(FakeCurlClient::Mode::Unavailable);
    CHECK_EQ(classify(unavailable_curl), "u");

    FakeCurlClient bit0_curl(FakeCurlClient::Mode::Bit0Ok);
    CHECK_EQ(classify(bit0_curl), "0");

    FakeCurlClient bit1_curl(FakeCurlClient::Mode::Bit1Ok);
    CHECK_EQ(classify(bit1_curl), "1");
}

void test_engine_discover_classify(TestContext& ctx) {
    TempDir dir;
    const std::string nft_log = dir.file("nft.log");
    const std::string script_path = dir.file("fake-nft");
    const std::string table_output =
        "table inet ytest {\n"
        "\tset yt4 {\n"
        "\t\ttype ipv4_addr\n"
        "\t\tflags timeout\n"
        "\t\telements = { 198.51.100.20 }\n"
        "\t}\n"
        "\tset ytp0 {\n"
        "\t\telements = { }\n"
        "\t}\n"
        "\tset ytp1 {\n"
        "\t\telements = { }\n"
        "\t}\n"
        "\tset ytbad {\n"
        "\t\telements = { }\n"
        "\t}\n"
        "}\n";

    std::string script = "#!/bin/sh\n";
    script += "printf '%s\\n' \"$@\" >> '";
    script += nft_log;
    script += "'\n";
    script += "if [ \"$1\" = \"list\" ] && [ \"$2\" = \"table\" ]; then\n";
    script += "cat <<'EOF'\n";
    script += table_output;
    script += "EOF\n";
    script += "fi\n";
    script += "exit 0\n";
    write_text(script_path, script);
    make_executable(ctx, script_path);

    ytsteer::Config cfg;
    cfg.state_path = dir.file("state");
    cfg.ipmap_path = dir.file("ipmap");
    cfg.bad_path = dir.file("bad");
    cfg.log_path = dir.file("log");
    cfg.tmp_dir = dir.path();
    cfg.pending_path = dir.file("pending");
    cfg.frontend_state_path = dir.file("frontend");
    cfg.frontend_fails_path = dir.file("frontend.fails");
    cfg.dnsmasq_conf_path = dir.file("dnsmasq.conf");
    cfg.nft_bin = script_path;
    cfg.table = "ytest";
    cfg.classify_timeout = 0.05;
    write_text(cfg.state_path,
               "wan 203.0.113.7\n"
               "ts 1700000000\n"
               "51200 0 ok\n");
    write_text(cfg.bad_path,
               "198.51.100.20 " + std::to_string(ytsteer::epoch_now() - 5) + "\n");

    ytsteer::Logger log(cfg.log_path);
    ytsteer::Nft nft(cfg);
    {
        FakeCurlClient curl(FakeCurlClient::Mode::TimeoutThenBit0Ok);
        ytsteer::Frontend frontend(cfg, log, nft, curl);
        ytsteer::Engine engine(cfg, log, nft, curl, frontend);
        engine.discover(0);
        CHECK(read_text(cfg.log_path).find("classify ip=198.51.100.20 class=0")
              != std::string::npos);
        CHECK(read_text(cfg.bad_path).empty());
        CHECK(read_text(nft_log).find("add\nelement\ninet\nytest\nytp0\n{ 198.51.100.20 }\n")
              != std::string::npos);
        CHECK(read_text(nft_log).find("ytbad") == std::string::npos);
    }

    write_text(cfg.ipmap_path, "");
    write_text(cfg.log_path, "");
    write_text(nft_log, "");
    {
        FakeCurlClient curl(FakeCurlClient::Mode::Timeout);
        ytsteer::Frontend frontend(cfg, log, nft, curl);
        ytsteer::Engine engine(cfg, log, nft, curl, frontend);
        engine.discover(0);
        CHECK(read_text(cfg.log_path).find("failed (retry)") != std::string::npos);
        CHECK(path_exists(cfg.bad_path));
        const int first_calls = curl.calls();
        CHECK(first_calls >= 4);
        CHECK(read_text(nft_log).find("ytbad") == std::string::npos);

        write_text(cfg.log_path, "");
        engine.discover(0);
        CHECK(curl.calls() == first_calls);
        CHECK(read_text(cfg.log_path).find("classify") == std::string::npos);

        write_text(cfg.bad_path,
                   "198.51.100.20 " + std::to_string(ytsteer::epoch_now() - 5) + "\n");
        write_text(cfg.log_path, "");
        write_text(nft_log, "");
        engine.discover(0);
        CHECK(read_text(cfg.log_path).find("classify ip=198.51.100.20 failed t=")
              != std::string::npos);
        CHECK(read_text(cfg.log_path).find("failed (retry)") == std::string::npos);
        CHECK(read_text(nft_log).find("add\nelement\ninet\nytest\nytbad\n{ 198.51.100.20 }\n")
              != std::string::npos);
    }

    write_text(cfg.bad_path, "");
    write_text(cfg.log_path, "");
    write_text(nft_log, "");
    {
        FakeCurlClient curl(FakeCurlClient::Mode::Unavailable);
        ytsteer::Frontend frontend(cfg, log, nft, curl);
        ytsteer::Engine engine(cfg, log, nft, curl, frontend);
        engine.discover(0);
        CHECK(read_text(cfg.log_path).find("classify ip=198.51.100.20 unavailable")
              != std::string::npos);
        CHECK(read_text(cfg.bad_path).empty());
        CHECK(read_text(nft_log).find("ytbad") == std::string::npos);
    }
}

void test_extract_ipv4(TestContext& ctx) {
    CHECK_EQ(ytsteer::extract_ipv4(""), (std::vector<std::string>{}));
    CHECK_EQ(ytsteer::extract_ipv4("no addresses here 1234"),
             (std::vector<std::string>{}));
    CHECK_EQ(ytsteer::extract_ipv4("1.2.3.256"), (std::vector<std::string>{}));
    CHECK_EQ(ytsteer::extract_ipv4("300.1.1.1"), (std::vector<std::string>{}));
    CHECK_EQ(ytsteer::extract_ipv4("1.2.3"), (std::vector<std::string>{}));

    const std::string text =
        "first ip=198.51.100.7:443, then 203.0.113.9 again 198.51.100.7 "
        "invalid 198.51.100.256 256.1.1.1 1.2.3 999.999.999.999 "
        "zero 0.0.0.0 max 255.255.255.255";
    CHECK_EQ(ytsteer::extract_ipv4(text),
             (std::vector<std::string>{"198.51.100.7",
                                       "203.0.113.9",
                                       "198.51.100.7",
                                       "0.0.0.0",
                                       "255.255.255.255"}));
}

void test_engine_pick_pair(TestContext& ctx) {
    TempDir dir;
    ytsteer::Config cfg;
    cfg.state_path = dir.file("state");
    cfg.ipmap_path = dir.file("ipmap");
    cfg.bad_path = dir.file("bad");
    cfg.log_path = dir.file("log");
    cfg.tmp_dir = dir.path();
    cfg.pending_path = dir.file("pending");
    cfg.frontend_state_path = dir.file("frontend");
    cfg.frontend_fails_path = dir.file("frontend.fails");
    cfg.dnsmasq_conf_path = dir.file("dnsmasq.conf");
    cfg.nft_bin = dir.file("missing-nft");

    ytsteer::Logger log(cfg.log_path);
    ytsteer::Nft nft(cfg);
    ytsteer::CurlClient curl;
    ytsteer::Frontend frontend(cfg, log, nft, curl);
    ytsteer::Engine engine(cfg, log, nft, curl, frontend);

    CHECK(!engine.pick_pair("10.0.0.1").has_value());

    write_text(cfg.state_path,
               "wan 203.0.113.7\n"
               "ts 1700000000\n"
               "51200 0 down\n"
               "51264 1 down\n");
    CHECK(!engine.pick_pair("10.0.0.1").has_value());

    write_text(cfg.state_path,
               "wan 203.0.113.7\n"
               "ts 1700000000\n"
               "51200 0 ok\n"
               "51264 1 down\n"
               "51328 1 ok\n"
               "51392 0 ok\n"
               "51520 1 down\n");

    const auto check_pair = [&](const std::string& ip, int block, int g) {
        const auto pair = engine.pick_pair(ip);
        CHECK(pair.has_value());
        if (pair.has_value()) {
            CHECK_EQ(pair->first, block);
            CHECK_EQ(pair->second, g);
        }
    };
    check_pair("10.0.0.0", 51200, 0);
    check_pair("10.0.0.1", 51328, 1);
    check_pair("10.0.0.2", 51392, 0);
    check_pair("10.0.0.3", 51200, 0);
    check_pair("10.0.0.4", 51328, 1);
    check_pair("10.0.0.255", 51200, 0);
    check_pair("192.168.1.4", 51328, 1);
}

void test_engine_bit_pass(TestContext& ctx) {
    TempDir dir;
    ytsteer::Config cfg;
    cfg.state_path = dir.file("state");
    cfg.ipmap_path = dir.file("ipmap");
    cfg.bad_path = dir.file("bad");
    cfg.log_path = dir.file("log");
    cfg.tmp_dir = dir.path();
    cfg.pending_path = dir.file("pending");
    cfg.frontend_state_path = dir.file("frontend");
    cfg.frontend_fails_path = dir.file("frontend.fails");
    cfg.dnsmasq_conf_path = dir.file("dnsmasq.conf");
    cfg.nft_bin = dir.file("missing-nft");

    ytsteer::Logger log(cfg.log_path);
    ytsteer::Nft nft(cfg);
    ytsteer::CurlClient curl;
    ytsteer::Frontend frontend(cfg, log, nft, curl);
    ytsteer::Engine engine(cfg, log, nft, curl, frontend);

    std::vector<int> held_fds;
    for (int port : {51200, 51201, 51202, 51203, 51208, 51209, 51210, 51211}) {
        const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) {
            continue;
        }
        sockaddr_in addr {};
        addr.sin_family = static_cast<sa_family_t>(AF_INET);
        addr.sin_port = htons(static_cast<std::uint16_t>(port));
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr),
                   static_cast<socklen_t>(sizeof(addr)))
                == 0
            && ::listen(fd, 1) == 0) {
            held_fds.push_back(fd);
        } else {
            ::close(fd);
        }
    }

    std::atomic<bool> cancel {true};
    const auto start = std::chrono::steady_clock::now();
    const char cancelled = engine.bit_pass("192.0.2.1", 51200, 0, 0, 0.05, &cancel);
    const double cancel_elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    CHECK_EQ(cancelled, 'u');
    CHECK(cancel_elapsed < 3.0);

    for (const int fd : held_fds) {
        ::close(fd);
    }

    const auto unreachable_start = std::chrono::steady_clock::now();
    const char unreachable = engine.bit_pass("192.0.2.1", 52224, 1, 0, 0.02, nullptr);
    const double unreachable_elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - unreachable_start)
            .count();
    CHECK(unreachable_elapsed < 3.0);
    CHECK(unreachable == '0' || unreachable == '1' || unreachable == 'u');
}

void test_nft_apply_rules(TestContext& ctx) {
    TempDir dir;
    const std::string args_path = dir.file("args");
    const std::string stdin_path = dir.file("stdin");
    const std::string script_path = dir.file("fake-nft");

    std::string script = "#!/bin/sh\n";
    script += "printf '%s\\n' \"$@\" > '";
    script += args_path;
    script += "'\n";
    script += "cat > '";
    script += stdin_path;
    script += "'\n";
    script += "exit 0\n";
    write_text(script_path, script);
    make_executable(ctx, script_path);

    ytsteer::Config cfg;
    cfg.nft_bin = script_path;
    cfg.table = "ytunit";
    cfg.lan = "10.77.0.0/24";
    cfg.lan_if = "br-unit";
    cfg.wan_if = "wwan-unit";

    ytsteer::Nft nft(cfg);

    std::string expected =
        "flush chain inet ytunit pre\n"
        "flush chain inet ytunit post\n"
        "flush chain inet ytunit dnsdelay\n"
        "add rule inet ytunit dnsdelay oifname \"br-unit\" ip saddr 10.77.0.0/24 ip daddr "
        "10.77.0.0/24 udp sport 53 queue num 301 bypass\n"
        "add rule inet ytunit pre iifname \"br-unit\" ip saddr 10.77.0.0/24 ip daddr @ytp0 tcp "
        "dport 443 ct state new counter ct mark set numgen inc mod 16 offset 1 return\n"
        "add rule inet ytunit pre iifname \"br-unit\" ip saddr 10.77.0.0/24 ip daddr @ytp1 tcp "
        "dport 443 ct state new counter ct mark set numgen inc mod 16 offset 1 return\n"
        "add rule inet ytunit pre iifname \"br-unit\" ip saddr 10.77.0.0/24 ip daddr @ytbad tcp "
        "dport 443 ct state new return\n"
        "add rule inet ytunit pre iifname \"br-unit\" ip saddr 10.77.0.0/24 ip daddr @yt4 tcp "
        "dport 443 tcp flags syn ct state new counter drop\n"
        "add rule inet ytunit pre iifname \"br-unit\" ip saddr 10.77.0.0/24 ip daddr @yt4 udp "
        "dport 443 counter reject\n"
        "add rule inet ytunit pre iifname \"br-unit\" ip saddr 10.77.0.0/24 ip daddr @ytui udp "
        "dport 443 counter reject\n"
        "add rule inet ytunit pre iifname \"br-unit\" ip saddr 10.77.0.0/24 ip daddr @ytui_pin udp "
        "dport 443 counter reject with icmp port-unreachable\n";

    struct Range {
        int mark;
        int p0;
        int p1;
    };
    const std::vector<Range> ranges = {
        {1, 51200, 51204},
        {2, 51208, 51212},
        {3, 51216, 51220},
        {4, 51224, 51228},
        {5, 51232, 51236},
        {6, 51240, 51244},
        {7, 51248, 51252},
        {8, 51256, 51260},
        {9, 51268, 51264},
        {10, 51276, 51272},
        {11, 51284, 51280},
        {12, 51292, 51288},
        {13, 51300, 51296},
        {14, 51308, 51304},
        {15, 51316, 51312},
        {16, 51324, 51320},
    };
    for (const Range& range : ranges) {
        expected += "add rule inet ytunit post oifname \"wwan-unit\" ip saddr 10.77.0.0/24 ip "
                    "daddr @ytp0 tcp dport 443 ct mark ";
        expected += std::to_string(range.mark);
        expected += " counter snat ip to 203.0.113.9:"s;
        expected += std::to_string(range.p0);
        expected += '-';
        expected += std::to_string(range.p0 + 3);
        expected += '\n';

        expected += "add rule inet ytunit post oifname \"wwan-unit\" ip saddr 10.77.0.0/24 ip "
                    "daddr @ytp1 tcp dport 443 ct mark ";
        expected += std::to_string(range.mark);
        expected += " counter snat ip to 203.0.113.9:"s;
        expected += std::to_string(range.p1);
        expected += '-';
        expected += std::to_string(range.p1 + 3);
        expected += '\n';
    }

    CHECK_EQ(static_cast<int>(split_lines_for_test(expected).size()), 43);
    const std::vector<ytsteer::BlockState> usable {{51200, 0}, {51264, 1}};
    CHECK(nft.apply_rules("203.0.113.9", usable));
    CHECK_EQ(read_text(args_path), "-f\n-\n"s);
    const std::string actual = read_text(stdin_path);
    CHECK_EQ(static_cast<int>(split_lines_for_test(actual).size()), 43);
    CHECK_EQ(actual, expected);

    CHECK(!nft.apply_rules("203.0.113.9", {}));
    CHECK_EQ(read_text(stdin_path), expected);

    cfg.quic_block = false;
    ytsteer::Nft nft_no_quic(cfg);
    CHECK(nft_no_quic.apply_rules("203.0.113.9", usable));
    const std::string no_quic = read_text(stdin_path);
    CHECK(no_quic.find("udp dport 443") == std::string::npos);
    CHECK(no_quic.find("snat ip to") != std::string::npos);
}

void test_nft_snapshot(TestContext& ctx) {
    TempDir dir;
    const std::string args_path = dir.file("args");
    const std::string snapshot_path = dir.file("snapshot.out");
    const std::string script_path = dir.file("fake-nft-list");

    const std::string snapshot_text =
        "table inet snapunit {\n"
        "\tset yt4 {\n"
        "\t\ttype ipv4_addr\n"
        "\t\tflags timeout\n"
        "\t\telements = { 198.51.100.1, 198.51.100.2 timeout 1h }\n"
        "\t}\n"
        "\tset ignored {\n"
        "\t\telements = { 203.0.113.99 }\n"
        "\t}\n"
        "\tset ytp0 {\n"
        "\t\telements = { 198.51.100.3 }\n"
        "\t}\n"
        "\tset ytp1 {\n"
        "\t\telements = { 198.51.100.4, 198.51.100.5 }\n"
        "\t}\n"
        "\tset ytbad {\n"
        "\t\telements = { 198.51.100.6 }\n"
        "\t}\n"
        "\tset ytui {\n"
        "\t\telements = { 198.51.100.7 }\n"
        "\t}\n"
        "\tset ytui_pin {\n"
        "\t\telements = { 198.51.100.8 }\n"
        "\t}\n"
        "\tchain pre {\n"
        "\t\ttype filter hook prerouting priority -160; policy accept;\n"
        "\t}\n"
        "}\n";
    write_text(snapshot_path, snapshot_text);

    std::string script = "#!/bin/sh\n";
    script += "printf '%s\\n' \"$@\" > '";
    script += args_path;
    script += "'\n";
    script += "cat '";
    script += snapshot_path;
    script += "'\n";
    write_text(script_path, script);
    make_executable(ctx, script_path);

    ytsteer::Config cfg;
    cfg.nft_bin = script_path;
    cfg.table = "snapunit";
    ytsteer::Nft nft(cfg);

    ytsteer::SetSnapshot snap;
    snap.yt4 = {"9.9.9.9"};
    snap.ytp1 = {"7.7.7.7"};
    snap.ytui = {"8.8.8.8"};
    CHECK(nft.snapshot_load(snap));
    CHECK_EQ(read_text(args_path), "list\ntable\ninet\nsnapunit\n"s);
    CHECK_EQ(snap.yt4, (std::vector<std::string>{"198.51.100.1", "198.51.100.2"}));
    CHECK_EQ(snap.ytp0, (std::vector<std::string>{"198.51.100.3"}));
    CHECK_EQ(snap.ytp1, (std::vector<std::string>{"198.51.100.4", "198.51.100.5"}));
    CHECK_EQ(snap.ytbad, (std::vector<std::string>{"198.51.100.6"}));
    CHECK_EQ(snap.ytui, (std::vector<std::string>{"198.51.100.7"}));
    CHECK_EQ(snap.ytui_pin, (std::vector<std::string>{"198.51.100.8"}));

    const std::string fail_script_path = dir.file("fake-nft-fail");
    write_text(fail_script_path, "#!/bin/sh\nexit 1\n");
    make_executable(ctx, fail_script_path);
    ytsteer::Config fail_cfg = cfg;
    fail_cfg.nft_bin = fail_script_path;
    ytsteer::Nft fail_nft(fail_cfg);
    ytsteer::SetSnapshot fail_snap;
    CHECK(!fail_nft.snapshot_load(fail_snap));
}

void test_config_from_env(TestContext& ctx) {
    const std::vector<std::string> env_names = {
        "LAN",
        "LANIF",
        "WANIF",
        "SNI",
        "BLOCKS",
        "PROBE_TIMEOUT",
        "CLASSIFY_TIMEOUT",
        "FRONTEND_STATE",
        "YTSTEER_TABLE",
        "YTSTEER_SELF",
        "YTSTEER_INIT",
        "YTSTEER_LOG",
        "YTSTEER_STATE",
        "YTSTEER_IPMAP",
        "YTSTEER_BAD",
        "YTSTEER_FRONTEND_STATE",
        "YTSTEER_FRONTEND_FAILS",
        "YTSTEER_FRONTEND_LEGACY_CONF",
        "YTSTEER_DNSMASQ_CONF",
        "YTSTEER_DNSMASQ_INIT",
        "YTSTEER_TMP_DIR",
        "YTSTEER_PENDING",
        "YTSTEER_NFT_BIN",
        "YTSTEER_IP_BIN",
        "YTSTEER_NSLOOKUP_BIN",
        "YTSTEER_DNSMASQ_BIN",
        "YTSTEER_STEER",
        "YTSTEER_QUIC_BLOCK",
    };
    EnvRestore env(env_names);
    env.unset_all();

    const ytsteer::Config defaults = ytsteer::Config::from_env();
    CHECK_EQ(defaults.steer, true);
    CHECK_EQ(defaults.quic_block, true);
    CHECK_EQ(defaults.table, "ytsteer"s);
    CHECK_EQ(defaults.tmp_dir, "/tmp"s);
    CHECK_EQ(defaults.pending_path, "/tmp/ytsteer.pending"s);
    CHECK_EQ(defaults.frontend_fails_path, "/tmp/ytsteer.frontend.fails"s);
    CHECK_EQ(defaults.lan, "192.168.1.0/24"s);
    CHECK_EQ(defaults.lan_if, "br-lan"s);
    CHECK_EQ(defaults.wan_if, "wan"s);
    CHECK_EQ(defaults.sni, "steer.googlevideo.com"s);
    CHECK_EQ(defaults.probe_timeout, 2.0);
    CHECK_EQ(defaults.classify_timeout, 2.0);
    CHECK_EQ(static_cast<int>(defaults.blocks.size()), 16);
    CHECK_EQ(defaults.blocks.front(), 51200);
    CHECK_EQ(defaults.blocks.back(), 52160);

    TempDir dir;
    const std::string custom_tmp = dir.file("custom-tmp");
    env.set("YTSTEER_TABLE", "unit_table");
    env.set("YTSTEER_TMP_DIR", custom_tmp);
    env.set("BLOCKS", "51000 51064 51128");
    env.set("LAN", "10.20.30.0/24");
    env.set("LANIF", "br-lan-test");
    env.set("WANIF", "wan-test");
    env.set("SNI", "example.test");
    env.set("PROBE_TIMEOUT", "0.75");
    env.set("CLASSIFY_TIMEOUT", "2");
    env.set("YTSTEER_SELF", dir.file("self"));
    env.set("YTSTEER_INIT", dir.file("init"));
    env.set("YTSTEER_LOG", dir.file("log"));
    env.set("YTSTEER_STATE", dir.file("state"));
    env.set("YTSTEER_IPMAP", dir.file("ipmap"));
    env.set("YTSTEER_BAD", dir.file("bad"));
    env.set("YTSTEER_FRONTEND_STATE", dir.file("frontend"));
    env.set("YTSTEER_FRONTEND_LEGACY_CONF", dir.file("legacy"));
    env.set("YTSTEER_DNSMASQ_CONF", dir.file("dnsmasq.conf"));
    env.set("YTSTEER_DNSMASQ_INIT", dir.file("dnsmasq.init"));
    env.set("YTSTEER_NFT_BIN", dir.file("nft"));
    env.set("YTSTEER_IP_BIN", dir.file("ip"));
    env.set("YTSTEER_NSLOOKUP_BIN", dir.file("nslookup"));
    env.set("YTSTEER_DNSMASQ_BIN", dir.file("dnsmasq"));
    env.set("YTSTEER_STEER", "0");

    const ytsteer::Config cfg = ytsteer::Config::from_env();
    CHECK_EQ(cfg.steer, false);
    CHECK_EQ(cfg.quic_block, true);
    CHECK_EQ(cfg.table, "unit_table"s);
    CHECK_EQ(cfg.tmp_dir, custom_tmp);
    CHECK_EQ(cfg.frontend_fails_path, custom_tmp + "/ytsteer.frontend.fails");
    CHECK_EQ(cfg.pending_path, custom_tmp + "/ytsteer.pending");
    CHECK_EQ(cfg.blocks, (std::vector<int>{51000, 51064, 51128}));
    CHECK_EQ(cfg.lan, "10.20.30.0/24"s);
    CHECK_EQ(cfg.lan_if, "br-lan-test"s);
    CHECK_EQ(cfg.wan_if, "wan-test"s);
    CHECK_EQ(cfg.sni, "example.test"s);
    CHECK_EQ(cfg.probe_timeout, 0.75);
    CHECK_EQ(cfg.classify_timeout, 2.0);
    CHECK_EQ(cfg.self_path, dir.file("self"));
    CHECK_EQ(cfg.init_path, dir.file("init"));
    CHECK_EQ(cfg.log_path, dir.file("log"));
    CHECK_EQ(cfg.state_path, dir.file("state"));
    CHECK_EQ(cfg.ipmap_path, dir.file("ipmap"));
    CHECK_EQ(cfg.bad_path, dir.file("bad"));
    CHECK_EQ(cfg.frontend_state_path, dir.file("frontend"));
    CHECK_EQ(cfg.frontend_legacy_conf_path, dir.file("legacy"));
    CHECK_EQ(cfg.dnsmasq_conf_path, dir.file("dnsmasq.conf"));
    CHECK_EQ(cfg.dnsmasq_init_path, dir.file("dnsmasq.init"));

    env.set("YTSTEER_STEER", "OFF");
    CHECK_EQ(ytsteer::Config::from_env().steer, false);
    env.set("YTSTEER_STEER", "true");
    CHECK_EQ(ytsteer::Config::from_env().steer, true);
    env.set("YTSTEER_STEER", "bogus");
    CHECK_EQ(ytsteer::Config::from_env().steer, true);
    env.set("YTSTEER_QUIC_BLOCK", "0");
    CHECK_EQ(ytsteer::Config::from_env().quic_block, false);
    env.set("YTSTEER_QUIC_BLOCK", "OFF");
    CHECK_EQ(ytsteer::Config::from_env().quic_block, false);
    env.set("YTSTEER_QUIC_BLOCK", "true");
    CHECK_EQ(ytsteer::Config::from_env().quic_block, true);
    env.set("YTSTEER_QUIC_BLOCK", "bogus");
    CHECK_EQ(ytsteer::Config::from_env().quic_block, true);
    CHECK_EQ(cfg.nft_bin, dir.file("nft"));
    CHECK_EQ(cfg.ip_bin, dir.file("ip"));
    CHECK_EQ(cfg.nslookup_bin, dir.file("nslookup"));
    CHECK_EQ(cfg.dnsmasq_bin, dir.file("dnsmasq"));

    env.set("YTSTEER_FRONTEND_FAILS", dir.file("fails-override"));
    env.set("YTSTEER_PENDING", dir.file("pending-override"));
    const ytsteer::Config overridden = ytsteer::Config::from_env();
    CHECK_EQ(overridden.frontend_fails_path, dir.file("fails-override"));
    CHECK_EQ(overridden.pending_path, dir.file("pending-override"));

    env.unset("YTSTEER_FRONTEND_STATE");
    env.set("FRONTEND_STATE", dir.file("frontend-legacy-env"));
    const ytsteer::Config legacy_frontend = ytsteer::Config::from_env();
    CHECK_EQ(legacy_frontend.frontend_state_path, dir.file("frontend-legacy-env"));
}

void test_logger_rotation(TestContext& ctx) {
    TempDir dir;
    auto marker_line = [](int idx) {
        std::string number = std::to_string(idx);
        while (number.size() < 4) {
            number.insert(number.begin(), '0');
        }
        std::string line = "L" + number + " ";
        line.append(static_cast<std::size_t>(405 + (idx % 17)),
                    static_cast<char>('a' + (idx % 26)));
        line += '\n';
        return line;
    };
    auto count_newlines = [](const std::string& text) {
        return static_cast<std::size_t>(std::count(text.begin(), text.end(), '\n'));
    };
    auto prefill = [&](const std::string& path, int count) {
        std::string data;
        for (int i = 1; i <= count; ++i) {
            data += marker_line(i);
        }
        write_text(path, data);
    };

    const std::string log800 = dir.file("eight-hundred.log");
    prefill(log800, 800);
    CHECK(read_text(log800).size() > 262144);
    ytsteer::Logger logger800(log800);
    logger800.write("after");
    const std::string after800 = read_text(log800);
    CHECK(!after800.empty());
    if (!after800.empty()) {
        CHECK_EQ(after800.back(), '\n');
    }
    CHECK_EQ(count_newlines(after800), static_cast<std::size_t>(800));
    const std::vector<std::string> lines800 = split_lines_for_test(after800);
    CHECK_EQ(static_cast<int>(lines800.size()), 800);
    if (lines800.size() == 800) {
        CHECK(lines800.front().rfind("L0002 ", 0) == 0);
        CHECK_EQ(lines800.front(), marker_line(2).substr(0, marker_line(2).size() - 1));
        CHECK(lines800[798].rfind("L0800 ", 0) == 0);
        CHECK(lines800.back().ends_with(" after"));
    }

    const std::string log900 = dir.file("nine-hundred.log");
    prefill(log900, 900);
    CHECK(read_text(log900).size() > 262144);
    ytsteer::Logger logger900(log900);
    logger900.write("after");
    const std::string after900 = read_text(log900);
    CHECK(!after900.empty());
    if (!after900.empty()) {
        CHECK_EQ(after900.back(), '\n');
    }
    CHECK_EQ(count_newlines(after900), static_cast<std::size_t>(800));
    const std::vector<std::string> lines900 = split_lines_for_test(after900);
    CHECK_EQ(static_cast<int>(lines900.size()), 800);
    if (lines900.size() == 800) {
        CHECK(lines900.front().rfind("L0102 ", 0) == 0);
        CHECK_EQ(lines900.front(), marker_line(102).substr(0, marker_line(102).size() - 1));
        CHECK(lines900[798].rfind("L0900 ", 0) == 0);
        CHECK(lines900.back().ends_with(" after"));
    }

    const std::string short_log = dir.file("short.log");
    const std::string short_original = "first line\nsecond line\n";
    write_text(short_log, short_original);
    ytsteer::Logger logger_short(short_log);
    logger_short.write("hello");
    const std::string short_after = read_text(short_log);
    CHECK(short_after.rfind(short_original, 0) == 0);
    const std::vector<std::string> short_lines = split_lines_for_test(short_after);
    CHECK_EQ(static_cast<int>(short_lines.size()), 3);
    if (short_lines.size() == 3) {
        CHECK(short_lines.back().ends_with(" hello"));
    }

    const std::string normal_log = dir.file("normal.log");
    std::string normal_data;
    for (int i = 1; i <= 800; ++i) {
        normal_data += "short" + std::to_string(i % 10) + "\n";
    }
    CHECK(normal_data.size() < 262144);
    write_text(normal_log, normal_data);
    ytsteer::Logger logger_normal(normal_log);
    logger_normal.write("kept");
    const std::string normal_after = read_text(normal_log);
    CHECK(normal_after.rfind(normal_data, 0) == 0);
    CHECK_EQ(count_newlines(normal_after), static_cast<std::size_t>(801));
    const std::vector<std::string> normal_lines = split_lines_for_test(normal_after);
    CHECK_EQ(static_cast<int>(normal_lines.size()), 801);
    if (normal_lines.size() == 801) {
        CHECK(normal_lines.back().ends_with(" kept"));
    }
}

void test_run_command(TestContext& ctx) {
    const ytsteer::CommandResult result =
        ytsteer::run_command({"sh", "-c", "cat; echo err >&2; exit 7"}, "hello");
    CHECK(result.started);
    CHECK_EQ(result.exit_code, 7);
    CHECK_EQ(result.out, "hello"s);
    CHECK_EQ(result.err, "err\n"s);
    CHECK(result.out.find("err") == std::string::npos);
    CHECK(result.err.find("hello") == std::string::npos);

    const auto start = std::chrono::steady_clock::now();
    const ytsteer::CommandResult missing =
        ytsteer::run_command({"ytsteer-unit-nonexistent-executable-9f8e7d"});
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    CHECK(!missing.started);
    CHECK_EQ(missing.exit_code, -1);
    CHECK_EQ(missing.out, ""s);
    CHECK_EQ(missing.err, ""s);
    CHECK(elapsed < 2.0);
}

void test_dnsmasq_custom_table(TestContext& ctx) {
    ytsteer::Config cfg;
    cfg.table = "customtable";

    const std::string strip_input =
        "server=10.0.0.53\n"
        "nftset=/example.com/4#inet#customtable#yt4\n"
        "nftset=/example.com/4#inet#customtable#ytui\n"
        "nftset=/example.com/4#inet#ytsteer#yt4\n"
        "nftset=/example.com/4#inet#ytsteer#ytui\n"
        "nftset=/example.com/4#inet#othertable#yt4\n"
        "nftset=/example.com/4#inet#customtable#other\n"
        "address=/youtube.com/192.0.2.1\n"
        "conf-file=/etc/ytsteer-frontend.conf\n"
        "address=/other.example/192.0.2.1\n"
        "# ytsteer-frontend begin\n"
        "address=/youtube.com/192.0.2.9\n"
        "# ytsteer-frontend end\n"
        "server=10.0.0.54\n";
    CHECK_EQ(ytsteer::strip_dnsmasq_conf(strip_input, cfg),
             "server=10.0.0.53\n"
             "nftset=/example.com/4#inet#othertable#yt4\n"
             "nftset=/example.com/4#inet#customtable#other\n"
             "address=/other.example/192.0.2.1\n"
             "server=10.0.0.54\n");

    const std::string transform_input =
        "server=10.0.0.53\n"
        "nftset=/example.com/4#inet#customtable#yt4\n"
        "address=/youtube.com/192.0.2.1\n"
        "conf-file=/etc/ytsteer-frontend.conf\n"
        "# ytsteer-frontend begin\n"
        "address=/junk/192.0.2.1\n"
        "# ytsteer-frontend end\n";
    CHECK_EQ(ytsteer::transform_dnsmasq_conf(transform_input, "203.0.113.20", cfg),
             "server=10.0.0.53\n"
             "nftset=/example.com/4#inet#customtable#yt4\n"s
                 + frontend_block("203.0.113.20"));
}

void test_ipmap_put_concurrent(TestContext& ctx) {
    TempDir dir;
    const std::string path = dir.file("concurrent.ipmap");
    constexpr int thread_count = 8;
    constexpr int iterations = 25;
    std::atomic<bool> start {false};
    std::atomic<int> ready {0};
    std::vector<std::thread> threads;
    threads.reserve(static_cast<std::size_t>(thread_count));
    for (int i = 0; i < thread_count; ++i) {
        threads.emplace_back([&, i]() {
            ready.fetch_add(1, std::memory_order_release);
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (int n = 0; n < iterations; ++n) {
                const int cls = (n == iterations - 1) ? (i % 2) : ((i + n + 1) % 2);
                const int64_t ts = 1000 + n;
                ytsteer::ipmap_put(path, "10.0.0." + std::to_string(i + 1), cls, ts);
            }
        });
    }
    while (ready.load(std::memory_order_acquire) < thread_count) {
        std::this_thread::yield();
    }
    start.store(true, std::memory_order_release);
    for (std::thread& thread : threads) {
        thread.join();
    }

    const std::string data = read_text(path);
    CHECK_EQ(static_cast<int>(split_lines_for_test(data).size()), thread_count);
    std::string expected_lines;
    for (int i = 0; i < thread_count; ++i) {
        expected_lines += "10.0.0." + std::to_string(i + 1) + " " + std::to_string(i % 2)
                          + " 1024\n";
    }
    CHECK_EQ(sorted_lines(data), sorted_lines(expected_lines));
    for (int i = 0; i < thread_count; ++i) {
        const std::string ip = "10.0.0." + std::to_string(i + 1);
        const auto cls = ytsteer::ipmap_class(path, ip, 1100);
        CHECK(cls.has_value());
        if (cls.has_value()) {
            CHECK_EQ(*cls, i % 2);
        }
    }
    for (int cls = 0; cls < 2; ++cls) {
        const std::string ref = ytsteer::ref_ip(path, cls, 1100);
        CHECK(!ref.empty());
        bool found = false;
        for (int i = 0; i < thread_count; ++i) {
            if (i % 2 == cls && ref == "10.0.0." + std::to_string(i + 1)) {
                found = true;
            }
        }
        CHECK(found);
    }
}

void test_frontend_cancel(TestContext& ctx) {
    TempDir dir;
    ytsteer::Config cfg;
    cfg.state_path = dir.file("state");
    cfg.ipmap_path = dir.file("ipmap");
    cfg.bad_path = dir.file("bad");
    cfg.log_path = dir.file("log");
    cfg.tmp_dir = dir.path();
    cfg.pending_path = dir.file("pending");
    cfg.frontend_state_path = dir.file("frontend");
    cfg.frontend_fails_path = dir.file("frontend.fails");
    cfg.dnsmasq_conf_path = dir.file("dnsmasq.conf");
    cfg.nft_bin = dir.file("missing-nft");
    cfg.nslookup_bin = dir.file("missing-nslookup");
    cfg.dnsmasq_bin = dir.file("missing-dnsmasq");
    cfg.dnsmasq_init_path = dir.file("missing-dnsmasq-init");

    ytsteer::Logger log(cfg.log_path);
    ytsteer::Nft nft(cfg);
    ytsteer::CurlClient curl;
    ytsteer::Frontend frontend(cfg, log, nft, curl);

    std::atomic<bool> cancel {true};
    const auto start = std::chrono::steady_clock::now();
    CHECK(!frontend.probe_ip("127.0.0.1", &cancel));
    CHECK(frontend.candidates(&cancel).empty());
    CHECK(!frontend.rotate("192.0.2.1", &cancel));
    frontend.check(&cancel);
    CHECK(!curl.frontend_probe_ip("127.0.0.1", cfg, &cancel));
    const double elapsed =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    CHECK(elapsed < 2.0);
    CHECK(!path_exists(cfg.log_path));
    CHECK(!path_exists(dir.file("ytsteer.front.lock")));
}

void test_curl_probe_bind_failure(TestContext& ctx) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(fd >= 0);
    if (fd < 0) {
        return;
    }
    sockaddr_in addr {};
    addr.sin_family = static_cast<sa_family_t>(AF_INET);
    addr.sin_port = 0;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    const bool bound =
        ::bind(fd, reinterpret_cast<const sockaddr*>(&addr), static_cast<socklen_t>(sizeof(addr)))
        == 0;
    CHECK(bound);
    int held_port = 0;
    if (bound) {
        sockaddr_in got {};
        socklen_t got_len = static_cast<socklen_t>(sizeof(got));
        if (::getsockname(fd, reinterpret_cast<sockaddr*>(&got), &got_len) == 0) {
            held_port = static_cast<int>(ntohs(got.sin_port));
        }
    }
    CHECK(held_port > 0);

    if (held_port > 0) {
        ytsteer::Config cfg;
        cfg.sni = "steer.googlevideo.com";
        ytsteer::CurlClient curl;
        const ytsteer::ProbeOutcome outcome = curl.probe(cfg, "127.0.0.1", held_port, 0.2);
        CHECK_EQ(outcome.exit_code, 45);
    }
    ::close(fd);
}

void test_frontend_check_lock_busy(TestContext& ctx) {
    TempDir dir;
    ytsteer::Config cfg;
    cfg.log_path = dir.file("log");
    cfg.tmp_dir = dir.path();
    cfg.pending_path = dir.file("pending");
    cfg.state_path = dir.file("state");
    cfg.ipmap_path = dir.file("ipmap");
    cfg.bad_path = dir.file("bad");
    cfg.frontend_state_path = dir.file("frontend");
    cfg.frontend_fails_path = dir.file("frontend.fails");
    cfg.dnsmasq_conf_path = dir.file("dnsmasq.conf");
    cfg.nft_bin = dir.file("missing-nft");
    cfg.nslookup_bin = dir.file("missing-nslookup");
    cfg.dnsmasq_bin = dir.file("missing-dnsmasq");
    cfg.dnsmasq_init_path = dir.file("missing-dnsmasq-init");

    const std::string lock_dir = dir.file("ytsteer.front.lock");
    CHECK(::mkdir(lock_dir.c_str(), static_cast<mode_t>(0755)) == 0);

    ytsteer::Logger log(cfg.log_path);
    ytsteer::Nft nft(cfg);
    ytsteer::CurlClient curl;
    ytsteer::Frontend frontend(cfg, log, nft, curl);
    frontend.check();

    CHECK(read_text(cfg.log_path).find("frontend check busy") != std::string::npos);
    CHECK(::rmdir(lock_dir.c_str()) == 0);
    CHECK(!path_exists(lock_dir));
}

void test_engine_discover_restore(TestContext& ctx) {
    TempDir dir;
    const std::string nft_log = dir.file("nft.log");
    const std::string script_path = dir.file("fake-nft");
    const std::string table_output =
        "table inet ytest {\n"
        "\tset yt4 {\n"
        "\t\ttype ipv4_addr\n"
        "\t\tflags timeout\n"
        "\t\telements = { 198.51.100.10 }\n"
        "\t}\n"
        "\tset ytp0 {\n"
        "\t\telements = { }\n"
        "\t}\n"
        "\tset ytp1 {\n"
        "\t\telements = { }\n"
        "\t}\n"
        "\tset ytbad {\n"
        "\t\telements = { }\n"
        "\t}\n"
        "}\n";

    std::string script = "#!/bin/sh\n";
    script += "printf '%s\\n' \"$@\" >> '";
    script += nft_log;
    script += "'\n";
    script += "if [ \"$1\" = \"list\" ] && [ \"$2\" = \"table\" ]; then\n";
    script += "cat <<'EOF'\n";
    script += table_output;
    script += "EOF\n";
    script += "fi\n";
    script += "exit 0\n";
    write_text(script_path, script);
    make_executable(ctx, script_path);

    ytsteer::Config cfg;
    cfg.state_path = dir.file("state");
    cfg.ipmap_path = dir.file("ipmap");
    cfg.bad_path = dir.file("bad");
    cfg.log_path = dir.file("log");
    cfg.tmp_dir = dir.path();
    cfg.pending_path = dir.file("pending");
    cfg.frontend_state_path = dir.file("frontend");
    cfg.frontend_fails_path = dir.file("frontend.fails");
    cfg.dnsmasq_conf_path = dir.file("dnsmasq.conf");
    cfg.nft_bin = script_path;
    cfg.table = "ytest";
    cfg.nslookup_bin = dir.file("missing-nslookup");
    cfg.dnsmasq_bin = dir.file("missing-dnsmasq");
    cfg.dnsmasq_init_path = dir.file("missing-dnsmasq-init");

    write_text(cfg.state_path,
               "wan 203.0.113.7\n"
               "ts 1700000000\n"
               "51200 0 ok\n");
    write_text(cfg.ipmap_path,
               "198.51.100.10 0 " + std::to_string(ytsteer::epoch_now()) + "\n");
    write_text(cfg.bad_path,
               "198.51.100.10 " + std::to_string(ytsteer::epoch_now() - 5) + "\n");

    ytsteer::Logger log(cfg.log_path);
    ytsteer::Nft nft(cfg);
    ytsteer::CurlClient curl;
    ytsteer::Frontend frontend(cfg, log, nft, curl);
    ytsteer::Engine engine(cfg, log, nft, curl, frontend);
    engine.discover(0);

    const std::string log_text = read_text(cfg.log_path);
    CHECK(log_text.find("restore ip=198.51.100.10 class=0") != std::string::npos);
    CHECK(read_text(cfg.bad_path).empty());
    const std::string nft_text = read_text(nft_log);
    CHECK(nft_text.find("list\ntable\ninet\nytest\n") != std::string::npos);
    CHECK(nft_text.find("add\nelement\ninet\nytest\nytp0\n{ 198.51.100.10 }\n")
          != std::string::npos);

    write_text(cfg.ipmap_path, "");
    write_text(cfg.bad_path,
               "198.51.100.10 " + std::to_string(ytsteer::epoch_now()) + "\n");
    write_text(cfg.log_path, "");
    engine.discover(0);
    CHECK(read_text(cfg.log_path).find("classify ip=198.51.100.10") == std::string::npos);
}

void test_nft_apply_quic_rules(TestContext& ctx) {
    TempDir dir;
    const std::string args_path = dir.file("args");
    const std::string stdin_path = dir.file("stdin");
    const std::string script_path = dir.file("fake-nft");

    std::string script = "#!/bin/sh\n";
    script += "printf '%s\\n' \"$@\" > '";
    script += args_path;
    script += "'\n";
    script += "cat > '";
    script += stdin_path;
    script += "'\n";
    script += "exit 0\n";
    write_text(script_path, script);
    make_executable(ctx, script_path);

    ytsteer::Config cfg;
    cfg.nft_bin = script_path;
    cfg.table = "ytlite";
    cfg.lan = "10.77.0.0/24";
    cfg.lan_if = "br-lite";

    const ytsteer::Nft nft(cfg);
    CHECK_EQ(nft.apply_quic_rules(), true);
    CHECK_EQ(read_text(args_path), "-f\n-\n"s);

    const std::string expected =
        "flush chain inet ytlite pre\n"
        "flush chain inet ytlite post\n"
        "flush chain inet ytlite dnsdelay\n"
        "add rule inet ytlite pre iifname \"br-lite\" ip saddr 10.77.0.0/24 ip daddr @yt4 udp "
        "dport 443 counter reject\n"
        "add rule inet ytlite pre iifname \"br-lite\" ip saddr 10.77.0.0/24 ip daddr @ytui udp "
        "dport 443 counter reject\n"
        "add rule inet ytlite pre iifname \"br-lite\" ip saddr 10.77.0.0/24 ip daddr @ytui_pin udp "
        "dport 443 counter reject with icmp port-unreachable\n";
    const std::string batch = read_text(stdin_path);
    CHECK_EQ(batch, expected);
    CHECK(batch.find("snat") == std::string::npos);
    CHECK(batch.find("numgen") == std::string::npos);
    CHECK(batch.find("drop") == std::string::npos);
    CHECK(batch.find("queue num 301") == std::string::npos);

    cfg.quic_block = false;
    ytsteer::Nft nft_no_quic(cfg);
    CHECK_EQ(nft_no_quic.apply_quic_rules(), true);
    const std::string no_quic_batch = read_text(stdin_path);
    const std::string no_quic_expected =
        "flush chain inet ytlite pre\n"
        "flush chain inet ytlite post\n"
        "flush chain inet ytlite dnsdelay\n";
    CHECK_EQ(no_quic_batch, no_quic_expected);
}

void test_engine_refresh_steer_off(TestContext& ctx) {
    TempDir dir;
    const std::string nft_log = dir.file("nft.log");
    const std::string ip_log = dir.file("ip.log");
    const std::string nft_script = dir.file("fake-nft");
    const std::string ip_script = dir.file("fake-ip");

    write_text(nft_script,
               "#!/bin/sh\n"
               "printf '%s\\n' \"$@\" >> '"
                   + nft_log
                   + "'\n"
                     "cat >/dev/null\n"
                     "exit 0\n");
    write_text(ip_script,
               "#!/bin/sh\n"
               "printf '%s\\n' \"$@\" >> '"
                   + ip_log
                   + "'\n"
                     "exit 0\n");
    make_executable(ctx, nft_script);
    make_executable(ctx, ip_script);

    ytsteer::Config cfg;
    cfg.steer = false;
    cfg.table = "ytlite";
    cfg.nft_bin = nft_script;
    cfg.ip_bin = ip_script;
    cfg.log_path = dir.file("log");
    cfg.state_path = dir.file("state");
    cfg.ipmap_path = dir.file("ipmap");
    cfg.bad_path = dir.file("bad");
    cfg.frontend_state_path = dir.file("frontend");
    cfg.frontend_fails_path = dir.file("frontend.fails");
    cfg.tmp_dir = dir.path();

    ytsteer::Logger log(cfg.log_path);
    ytsteer::Nft nft(cfg);
    ytsteer::CurlClient curl;
    ytsteer::Frontend frontend(cfg, log, nft, curl);
    ytsteer::Engine engine(cfg, log, nft, curl, frontend);
    engine.refresh(0);

    CHECK(!path_exists(ip_log));
    CHECK(read_text(cfg.log_path).find("refresh steer=off quic=ok") != std::string::npos);
    CHECK(read_text(nft_log).find("-f\n-\n") != std::string::npos);

    write_text(cfg.log_path, "");
    cfg.quic_block = false;
    ytsteer::Logger no_quic_log(cfg.log_path);
    ytsteer::Nft no_quic_nft(cfg);
    ytsteer::CurlClient no_quic_curl;
    ytsteer::Frontend no_quic_frontend(cfg, no_quic_log, no_quic_nft, no_quic_curl);
    ytsteer::Engine no_quic_engine(cfg, no_quic_log, no_quic_nft, no_quic_curl, no_quic_frontend);
    no_quic_engine.refresh(0);
    CHECK(read_text(cfg.log_path).find("refresh steer=off quic=off") != std::string::npos);
}

}  // namespace

int main() {
    TestContext ctx;
    test_state_helpers(ctx);
    test_ipmap(ctx);
    test_bad_strike(ctx);
    test_bad_clear(ctx);
    test_bad_hold_ips(ctx);
    test_frontend_state(ctx);
    test_dnsmasq_transform(ctx);
    test_score_probe(ctx);
    test_classify_result(ctx);
    test_extract_ipv4(ctx);
    test_engine_pick_pair(ctx);
    test_engine_bit_pass(ctx);
    test_engine_classify(ctx);
    test_engine_discover_classify(ctx);
    test_nft_apply_rules(ctx);
    test_nft_snapshot(ctx);
    test_config_from_env(ctx);
    test_logger_rotation(ctx);
    test_run_command(ctx);
    test_dnsmasq_custom_table(ctx);
    test_ipmap_put_concurrent(ctx);
    test_frontend_cancel(ctx);
    test_curl_probe_bind_failure(ctx);
    test_frontend_check_lock_busy(ctx);
    test_engine_discover_restore(ctx);
    test_nft_apply_quic_rules(ctx);
    test_engine_refresh_steer_off(ctx);

    if (ctx.failures == 0) {
        std::cout << ctx.checks << " checks passed\n";
        return 0;
    }
    std::cerr << ctx.failures << " of " << ctx.checks << " checks failed\n";
    return 1;
}
