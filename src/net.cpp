#include "net.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <curl/curl.h>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace ytsteer {
namespace {

void ensure_curl_initialized() {
    static const CURLcode init_code = curl_global_init(CURL_GLOBAL_DEFAULT);
    (void)init_code;
}

using CurlHandle = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;

size_t discard_write(char*, size_t size, size_t nmemb, void*) {
    return size * nmemb;
}

// NOLINTNEXTLINE(misc-const-correctness) - libcurl write callback signature
size_t append_write(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(ptr, size * nmemb);
    return size * nmemb;
}

struct ProgressContext {
    const std::atomic<bool>* cancel = nullptr;
};

// NOLINTNEXTLINE(misc-const-correctness) - libcurl progress callback signature
int xfer_progress(void* clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    const auto* ctx = static_cast<const ProgressContext*>(clientp);
    if (ctx->cancel != nullptr && ctx->cancel->load(std::memory_order_relaxed)) {
        return 1;
    }
    return 0;
}

std::string trim(std::string_view sv) {
    size_t begin = 0;
    size_t end = sv.size();
    while (begin < end && (sv.at(begin) == ' ' || sv.at(begin) == '\t' || sv.at(begin) == '\r')) {
        ++begin;
    }
    while (end > begin
           && (sv.at(end - 1) == ' ' || sv.at(end - 1) == '\t' || sv.at(end - 1) == '\r')) {
        --end;
    }
    return std::string(sv.substr(begin, end - begin));
}

Config copy_config(const Config& cfg) {
    return cfg;
}

std::vector<std::string>* snapshot_target(const std::string& name, SetSnapshot& snap) {
    if (name == "yt4") {
        return &snap.yt4;
    }
    if (name == "ytp0") {
        return &snap.ytp0;
    }
    if (name == "ytp1") {
        return &snap.ytp1;
    }
    if (name == "ytbad") {
        return &snap.ytbad;
    }
    if (name == "ytui") {
        return &snap.ytui;
    }
    if (name == "ytui_pin") {
        return &snap.ytui_pin;
    }
    return nullptr;
}

void parse_data_ipv4(const std::string& body, std::vector<std::string>& out) {
    const std::string marker = R"("data":")";
    size_t pos = 0;
    while ((pos = body.find(marker, pos)) != std::string::npos) {
        const size_t start = pos + marker.size();
        size_t p = start;
        bool ok = true;
        for (int part = 0; part < 4; ++part) {
            const size_t digits_start = p;
            while (p < body.size() && body.at(p) >= '0' && body.at(p) <= '9') {
                ++p;
            }
            if (p == digits_start) {
                ok = false;
                break;
            }
            if (part < 3) {
                if (p < body.size() && body.at(p) == '.') {
                    ++p;
                } else {
                    ok = false;
                    break;
                }
            }
        }
        if (ok && p < body.size() && body.at(p) == '"') {
            out.push_back(body.substr(start, p - start));
            pos = p + 1;
        } else {
            pos = start;
        }
    }
}

}  // namespace

ProbeOutcome CurlClient::probe(const Config& cfg,
                               const std::string& ip,
                               int local_port,
                               double timeout_secs,
                               const std::atomic<bool>* cancel) const {
    ensure_curl_initialized();
    ProbeOutcome outcome;
    outcome.http_code = "000";
    outcome.exit_code = 0;
    outcome.total_time = 0.0;

    const CurlHandle handle(curl_easy_init(), &curl_easy_cleanup);
    if (!handle) {
        outcome.exit_code = static_cast<int>(CURLE_FAILED_INIT);
        return outcome;
    }

    std::string resolve_entry = cfg.sni;
    resolve_entry += ":443:";
    resolve_entry += ip;
    curl_slist* resolve = curl_slist_append(nullptr, resolve_entry.c_str());
    if (resolve == nullptr) {
        outcome.exit_code = static_cast<int>(CURLE_OUT_OF_MEMORY);
        return outcome;
    }

    const std::string url = "https://" + cfg.sni + "/";
    long timeout_ms = static_cast<long>(std::llround(timeout_secs * 1000.0));
    if (timeout_ms < 1) {
        timeout_ms = 1;
    }

    ProgressContext progress{cancel};
    std::array<char, CURL_ERROR_SIZE> error_buffer{};

    CURL* easy = handle.get();
    curl_easy_setopt(easy, CURLOPT_URL, url.c_str());
    curl_easy_setopt(easy, CURLOPT_RESOLVE, resolve);
    curl_easy_setopt(easy, CURLOPT_LOCALPORT, static_cast<long>(local_port));
    curl_easy_setopt(easy, CURLOPT_LOCALPORTRANGE, 1L);
    curl_easy_setopt(easy, CURLOPT_TIMEOUT_MS, timeout_ms);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, discard_write);
    curl_easy_setopt(easy, CURLOPT_WRITEDATA, nullptr);
    curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, xfer_progress);
    curl_easy_setopt(easy, CURLOPT_XFERINFODATA, &progress);
    curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, error_buffer.data());

    const CURLcode result = curl_easy_perform(easy);

    long response_code = 0;
    curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &response_code);
    double total_time = 0.0;
    curl_easy_getinfo(easy, CURLINFO_TOTAL_TIME, &total_time);

    if (response_code > 0) {
        outcome.http_code = std::to_string(response_code);
    } else {
        outcome.http_code = "000";
    }
    outcome.total_time = total_time;
    outcome.exit_code = static_cast<int>(result);

    if (result != CURLE_OK) {
        std::string error_text(error_buffer.data());
        for (char& ch : error_text) {
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<char>(ch - 'A' + 'a');
            }
        }
        if (result == CURLE_INTERFACE_FAILED || error_text.find("bind") != std::string::npos
            || error_text.find("local port") != std::string::npos) {
            outcome.exit_code = 45;
        }
    }

    curl_slist_free_all(resolve);
    return outcome;
}

bool CurlClient::frontend_probe_ip(const std::string& ip,
                                   const Config& cfg,
                                   const std::atomic<bool>* cancel) const {
    if (ip.empty()) {
        return false;
    }
    ensure_curl_initialized();

    for (const std::string& host : cfg.frontend_probe_hosts) {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
            return false;
        }
        const CurlHandle handle(curl_easy_init(), &curl_easy_cleanup);
        if (!handle) {
            return false;
        }
        std::string resolve_entry = host;
        resolve_entry += ":443:";
        resolve_entry += ip;
        curl_slist* resolve = curl_slist_append(nullptr, resolve_entry.c_str());
        if (resolve == nullptr) {
            return false;
        }
        const std::string url = "https://" + host + "/";
        ProgressContext progress{cancel};
        CURL* easy = handle.get();
        curl_easy_setopt(easy, CURLOPT_URL, url.c_str());
        curl_easy_setopt(easy, CURLOPT_RESOLVE, resolve);
        curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 2L);
        curl_easy_setopt(easy, CURLOPT_TIMEOUT, 3L);
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 0L);
        curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, discard_write);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, nullptr);
        curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, xfer_progress);
        curl_easy_setopt(easy, CURLOPT_XFERINFODATA, &progress);

        const CURLcode result = curl_easy_perform(easy);
        long response_code = 0;
        curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &response_code);
        curl_slist_free_all(resolve);

        if (result != CURLE_OK) {
            return false;
        }
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
            return false;
        }
        if (response_code < 100 || response_code > 599) {
            return false;
        }
    }
    return true;
}

std::vector<std::string> CurlClient::doh_resolve_a(const std::string& host, const Config&) const {
    ensure_curl_initialized();
    std::vector<std::string> result_ips;
    const CurlHandle handle(curl_easy_init(), &curl_easy_cleanup);
    if (!handle) {
        return result_ips;
    }
    const std::string url = "https://dns.google/resolve?name=" + host + "&type=A";
    std::string body;
    CURL* easy = handle.get();
    curl_easy_setopt(easy, CURLOPT_URL, url.c_str());
    curl_easy_setopt(easy, CURLOPT_TIMEOUT, 4L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, append_write);
    curl_easy_setopt(easy, CURLOPT_WRITEDATA, &body);

    const CURLcode result = curl_easy_perform(easy);
    if (result != CURLE_OK) {
        return result_ips;
    }
    parse_data_ipv4(body, result_ips);
    return result_ips;
}

Nft::Nft(const Config& cfg)
    : cfg_(copy_config(cfg)) {}

void Nft::ensure_table() const {
    const std::scoped_lock lock(mutex_);
    const auto run = [this](const std::vector<std::string>& args) { (void)run_command(args); };
    run({cfg_.nft_bin, "add", "table", "inet", cfg_.table});
    run({cfg_.nft_bin,
         "add",
         "set",
         "inet",
         cfg_.table,
         "yt4",
         "{ type ipv4_addr; flags timeout; timeout 1h; }"});
    run({cfg_.nft_bin,
         "add",
         "set",
         "inet",
         cfg_.table,
         "ytp0",
         "{ type ipv4_addr; flags timeout; timeout 1h; }"});
    run({cfg_.nft_bin,
         "add",
         "set",
         "inet",
         cfg_.table,
         "ytp1",
         "{ type ipv4_addr; flags timeout; timeout 1h; }"});
    run({cfg_.nft_bin,
         "add",
         "set",
         "inet",
         cfg_.table,
         "ytbad",
         "{ type ipv4_addr; flags timeout; timeout 30m; }"});
    run({cfg_.nft_bin,
         "add",
         "set",
         "inet",
         cfg_.table,
         "ytui",
         "{ type ipv4_addr; flags timeout; timeout 1h; }"});
    run({cfg_.nft_bin, "add", "set", "inet", cfg_.table, "ytui_pin", "{ type ipv4_addr; }"});
    run({cfg_.nft_bin,
         "add",
         "chain",
         "inet",
         cfg_.table,
         "pre",
         "{ type filter hook prerouting priority -160; policy accept; }"});
    run({cfg_.nft_bin,
         "add",
         "chain",
         "inet",
         cfg_.table,
         "post",
         "{ type nat hook postrouting priority 99; policy accept; }"});
    run({cfg_.nft_bin,
         "add",
         "chain",
         "inet",
         cfg_.table,
         "dnsdelay",
         "{ type filter hook output priority -150; policy accept; }"});
}

void Nft::delete_table() const {
    const std::scoped_lock lock(mutex_);
    (void)run_command({cfg_.nft_bin, "delete", "table", "inet", cfg_.table});
}

bool Nft::table_exists() const {
    const std::scoped_lock lock(mutex_);
    const CommandResult result = run_command({cfg_.nft_bin, "list", "table", "inet", cfg_.table});
    return result.exit_code == 0;
}

bool Nft::pre_has_numgen() const {
    const std::scoped_lock lock(mutex_);
    const CommandResult result =
        run_command({cfg_.nft_bin, "list", "chain", "inet", cfg_.table, "pre"});
    return result.out.find("numgen") != std::string::npos;
}

bool Nft::pre_has_quic_reject() const {
    const std::scoped_lock lock(mutex_);
    const CommandResult result =
        run_command({cfg_.nft_bin, "list", "chain", "inet", cfg_.table, "pre"});
    return result.exit_code == 0 && result.out.find("udp dport 443") != std::string::npos;
}

std::vector<std::string> Nft::set_ips(const std::string& set_name) const {
    const std::scoped_lock lock(mutex_);
    const CommandResult result =
        run_command({cfg_.nft_bin, "list", "set", "inet", cfg_.table, set_name});
    if (result.exit_code != 0) {
        return {};
    }
    return extract_ipv4(result.out);
}

void Nft::add_element(const std::string& set_name, const std::string& ip) const {
    const std::scoped_lock lock(mutex_);
    (void)run_command(
        {cfg_.nft_bin, "add", "element", "inet", cfg_.table, set_name, "{ " + ip + " }"});
}

void Nft::delete_element(const std::string& set_name, const std::string& ip) const {
    const std::scoped_lock lock(mutex_);
    (void)run_command(
        {cfg_.nft_bin, "delete", "element", "inet", cfg_.table, set_name, "{ " + ip + " }"});
}

void Nft::flush_set(const std::string& set_name) const {
    const std::scoped_lock lock(mutex_);
    (void)run_command({cfg_.nft_bin, "flush", "set", "inet", cfg_.table, set_name});
}

bool Nft::snapshot_load(SetSnapshot& snap) const {
    const std::scoped_lock lock(mutex_);
    const CommandResult result = run_command({cfg_.nft_bin, "list", "table", "inet", cfg_.table});
    if (result.exit_code != 0) {
        return false;
    }
    snap.yt4.clear();
    snap.ytp0.clear();
    snap.ytp1.clear();
    snap.ytbad.clear();
    snap.ytui.clear();
    snap.ytui_pin.clear();

    std::vector<std::string>* target = nullptr;
    size_t pos = 0;
    while (pos < result.out.size()) {
        const size_t newline = result.out.find('\n', pos);
        const size_t line_end = newline == std::string::npos ? result.out.size() : newline;
        const std::string_view raw(result.out.data() + pos, line_end - pos);
        const std::string line = trim(raw);
        if (line.starts_with("set ") && line.find('{') != std::string::npos) {
            size_t k = 4;
            while (k < line.size() && (line.at(k) == ' ' || line.at(k) == '\t')) {
                ++k;
            }
            const size_t name_start = k;
            while (k < line.size() && line.at(k) != ' ' && line.at(k) != '\t'
                   && line.at(k) != '{') {
                ++k;
            }
            const std::string name = line.substr(name_start, k - name_start);
            target = snapshot_target(name, snap);
        } else if (line == "}") {
            target = nullptr;
        } else if (target != nullptr) {
            std::vector<std::string> ips = extract_ipv4(line);
            for (std::string& ip : ips) {
                target->push_back(std::move(ip));
            }
        }
        if (newline == std::string::npos) {
            break;
        }
        pos = newline + 1;
    }
    return true;
}

bool Nft::apply_rules(const std::string& wan, const std::vector<BlockState>& usable) const {
    if (usable.empty()) {
        return false;
    }
    const std::scoped_lock lock(mutex_);
    const int block_count = static_cast<int>(usable.size());
    const int mark_mod = block_count * 8;
    const std::string mod_text = std::to_string(mark_mod);
    const std::string& table = cfg_.table;
    const std::string& lan_if = cfg_.lan_if;
    const std::string& lan = cfg_.lan;
    const std::string& wan_if = cfg_.wan_if;

    std::string batch;
    const auto add_line = [&batch](const std::string& line) {
        batch += line;
        batch += '\n';
    };

    add_line("flush chain inet " + table + " pre");
    add_line("flush chain inet " + table + " post");
    add_line("flush chain inet " + table + " dnsdelay");
    add_line("add rule inet " + table + " dnsdelay oifname \"" + lan_if + "\" ip saddr " + lan
             + " ip daddr " + lan + " udp sport 53 queue num 301 bypass");
    add_line("add rule inet " + table + " pre iifname \"" + lan_if + "\" ip saddr " + lan
             + " ip daddr @ytp0 tcp dport 443 ct state new counter ct mark set numgen inc mod "
             + mod_text + " offset 1 return");
    add_line("add rule inet " + table + " pre iifname \"" + lan_if + "\" ip saddr " + lan
             + " ip daddr @ytp1 tcp dport 443 ct state new counter ct mark set numgen inc mod "
             + mod_text + " offset 1 return");
    add_line("add rule inet " + table + " pre iifname \"" + lan_if + "\" ip saddr " + lan
             + " ip daddr @ytbad tcp dport 443 ct state new return");
    add_line("add rule inet " + table + " pre iifname \"" + lan_if + "\" ip saddr " + lan
             + " ip daddr @yt4 tcp dport 443 tcp flags syn ct state new counter drop");
    if (cfg_.quic_block) {
        add_line("add rule inet " + table + " pre iifname \"" + lan_if + "\" ip saddr " + lan
                 + " ip daddr @yt4 udp dport 443 counter reject");
        add_line("add rule inet " + table + " pre iifname \"" + lan_if + "\" ip saddr " + lan
                 + " ip daddr @ytui udp dport 443 counter reject");
        add_line("add rule inet " + table + " pre iifname \"" + lan_if + "\" ip saddr " + lan
                 + " ip daddr @ytui_pin udp dport 443 counter reject with icmp port-unreachable");
    }

    int index = 0;
    for (const BlockState& state : usable) {
        for (int c = 0; c < 8; ++c) {
            const int mark = index * 8 + c + 1;
            const int c0 = state.block + 8 * c + 4 * state.g;
            const int c1 = state.block + 8 * c + 4 * (1 - state.g);
            std::string rule = "add rule inet ";
            rule += table;
            rule += " post oifname \"";
            rule += wan_if;
            rule += "\" ip saddr ";
            rule += lan;
            rule += " ip daddr @ytp0 tcp dport 443 ct mark ";
            rule += std::to_string(mark);
            rule += " counter snat ip to ";
            rule += wan;
            rule += ':';
            rule += std::to_string(c0);
            rule += '-';
            rule += std::to_string(c0 + 3);
            add_line(rule);
            rule = "add rule inet ";
            rule += table;
            rule += " post oifname \"";
            rule += wan_if;
            rule += "\" ip saddr ";
            rule += lan;
            rule += " ip daddr @ytp1 tcp dport 443 ct mark ";
            rule += std::to_string(mark);
            rule += " counter snat ip to ";
            rule += wan;
            rule += ':';
            rule += std::to_string(c1);
            rule += '-';
            rule += std::to_string(c1 + 3);
            add_line(rule);
        }
        ++index;
    }

    const CommandResult result = run_command({cfg_.nft_bin, "-f", "-"}, batch);
    return result.exit_code == 0;
}

bool Nft::apply_quic_rules() const {
    const std::scoped_lock lock(mutex_);
    const std::string& table = cfg_.table;
    const std::string& lan_if = cfg_.lan_if;
    const std::string& lan = cfg_.lan;

    std::string batch;
    const auto add_line = [&batch](const std::string& line) {
        batch += line;
        batch += '\n';
    };

    add_line("flush chain inet " + table + " pre");
    add_line("flush chain inet " + table + " post");
    add_line("flush chain inet " + table + " dnsdelay");
    if (cfg_.quic_block) {
        add_line("add rule inet " + table + " pre iifname \"" + lan_if + "\" ip saddr " + lan
                 + " ip daddr @yt4 udp dport 443 counter reject");
        add_line("add rule inet " + table + " pre iifname \"" + lan_if + "\" ip saddr " + lan
                 + " ip daddr @ytui udp dport 443 counter reject");
        add_line("add rule inet " + table + " pre iifname \"" + lan_if + "\" ip saddr " + lan
                 + " ip daddr @ytui_pin udp dport 443 counter reject with icmp port-unreachable");
    }

    const CommandResult result = run_command({cfg_.nft_bin, "-f", "-"}, batch);
    return result.exit_code == 0;
}

std::string Nft::list_table_combined() const {
    const std::scoped_lock lock(mutex_);
    const CommandResult result = run_command({cfg_.nft_bin, "list", "table", "inet", cfg_.table});
    return result.out + result.err;
}

std::vector<std::string> extract_ipv4(const std::string& text) {
    std::vector<std::string> result;
    const size_t n = text.size();
    size_t i = 0;
    while (i < n) {
        if (text.at(i) < '0' || text.at(i) > '9') {
            ++i;
            continue;
        }
        const size_t start = i;
        size_t p = i;
        bool valid = true;
        for (int part = 0; part < 4; ++part) {
            const size_t digits_start = p;
            long value = 0;
            while (p < n && text.at(p) >= '0' && text.at(p) <= '9') {
                if (value <= 255) {
                    value = value * 10 + static_cast<long>(text.at(p) - '0');
                    if (value > 255) {
                        value = 256;
                    }
                }
                ++p;
            }
            if (p == digits_start || value > 255) {
                valid = false;
                break;
            }
            if (part < 3) {
                if (p < n && text.at(p) == '.') {
                    ++p;
                } else {
                    valid = false;
                    break;
                }
            }
        }
        if (valid) {
            result.push_back(text.substr(start, p - start));
            i = p;
        } else if (p > start) {
            i = p;
        } else {
            ++i;
        }
    }
    return result;
}
}  // namespace ytsteer
