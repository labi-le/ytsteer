#include "engine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <initializer_list>
#include <iomanip>
#include <memory>
#include <poll.h>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {
static_assert(std::atomic<bool>::is_always_lock_free,
              "signal handler relies on a lock-free atomic stop flag");

std::atomic<bool>& signal_stop_flag() {
    static std::atomic<bool> flag{false};
    return flag;
}

struct SignalStopTarget {
    std::atomic<std::atomic<bool>*> pointer{nullptr};
};

static_assert(std::atomic<std::atomic<bool>*>::is_always_lock_free,
              "signal handler relies on a lock-free atomic stop target pointer");

SignalStopTarget& signal_stop_target() {
    static SignalStopTarget target;
    return target;
}

void clear_signal_stop_target(std::atomic<bool>* target) {
    std::atomic<std::atomic<bool>*>& slot = signal_stop_target().pointer;
    slot.compare_exchange_strong(target, nullptr, std::memory_order_relaxed);
}

void signal_handler(int) {
    signal_stop_flag().store(true, std::memory_order_relaxed);
    std::atomic<bool>* const target = signal_stop_target().pointer.load(std::memory_order_relaxed);
    if (target != nullptr)
        target->store(true, std::memory_order_relaxed);
}

std::string join_parts(std::initializer_list<std::string_view> parts) {
    std::size_t total = 0;
    for (const std::string_view part : parts)
        total += part.size();
    std::string out;
    out.reserve(total);
    for (const std::string_view part : parts)
        out.append(part);
    return out;
}

std::vector<std::string> split_ws(const std::string& s) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size()
               && (s.at(i) == ' ' || s.at(i) == '\t' || s.at(i) == '\r' || s.at(i) == '\n'))
            ++i;
        std::size_t j = i;
        while (j < s.size() && s.at(j) != ' ' && s.at(j) != '\t' && s.at(j) != '\r'
               && s.at(j) != '\n')
            ++j;
        if (j > i)
            out.push_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

std::vector<std::string> split_lines(const std::string& s) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= s.size()) {
        const std::size_t nl = s.find('\n', start);
        if (nl == std::string::npos) {
            if (start < s.size())
                out.push_back(s.substr(start));
            break;
        }
        out.push_back(s.substr(start, nl - start));
        start = nl + 1;
    }
    return out;
}

bool parse_i64(const std::string& s, int64_t& out) {
    if (s.empty())
        return false;
    const char* begin = s.data();
    const char* const end = begin + s.size();
    if (begin != end && *begin == '+')
        ++begin;
    int64_t value = 0;
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end)
        return false;
    out = value;
    return true;
}

int parse_int_default(const std::string& s, int def) {
    if (s.empty())
        return def;
    const char* begin = s.data();
    const char* const end = begin + s.size();
    if (begin != end && *begin == '+')
        ++begin;
    long value = 0;
    const auto result = std::from_chars(begin, end, value);
    if (result.ptr == begin)
        return def;
    return static_cast<int>(value);
}

bool valid_ipv4(const std::string& s) {
    int parts = 0;
    std::size_t i = 0;
    while (i <= s.size()) {
        const std::size_t dot = s.find('.', i);
        const std::size_t end = (dot == std::string::npos) ? s.size() : dot;
        if (end == i)
            return false;
        if (end - i > static_cast<std::size_t>(3))
            return false;
        int v = 0;
        for (std::size_t k = i; k < end; ++k) {
            const char c = s.at(k);
            if (c < '0' || c > '9')
                return false;
            v = v * 10 + (c - '0');
        }
        if (v > 255)
            return false;
        ++parts;
        if (dot == std::string::npos)
            break;
        i = dot + 1;
    }
    return parts == 4;
}

int last_octet(const std::string& ip) {
    const std::size_t pos = ip.find_last_of('.');
    const std::string tail = (pos == std::string::npos) ? ip : ip.substr(pos + 1);
    const char* begin = tail.data();
    const char* const end = begin + tail.size();
    if (begin != end && *begin == '+')
        ++begin;
    long value = 0;
    const auto result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr == begin)
        return 0;
    return static_cast<int>(value);
}

std::string fmt_two(double v) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(2) << v;
    return out.str();
}

std::string runtime_base(const ytsteer::Config& cfg) {
    return cfg.tmp_dir + "/ytsteer." + std::to_string(static_cast<long long>(getpid()));
}

ytsteer::Config copy_config(const ytsteer::Config& cfg) {
    return cfg;
}

// Both bit probes can time out together on a transient delay; retry on another slot before bad.
constexpr int kClassifyAttempts = 2;
}  // namespace

namespace ytsteer {

Engine::Engine(const Config& cfg, Logger& log, Nft& nft, CurlClient& curl, Frontend& frontend)
    : cfg_(copy_config(cfg)),
      log_(log),
      nft_(nft),
      curl_(curl),
      frontend_(frontend) {}

Engine::~Engine() {
    stop_.store(true);
    const int mp = monitor_pid_.load();
    if (mp > 0)
        kill(mp, SIGTERM);
    if (watch_thread_.joinable())
        watch_thread_.join();
    if (bg_thread_.joinable())
        bg_thread_.join();
    clear_signal_stop_target(&stop_);
}

char Engine::score_probe(const std::string& http_code, int curl_exit_code) {
    if (curl_exit_code == 45)
        return 'r';
    const std::string code = http_code.empty() ? std::string("000") : http_code;
    if (code == "000") {
        if (curl_exit_code == 28)
            return '0';
        if (curl_exit_code == 35 || curl_exit_code == 52 || curl_exit_code == 56)
            return '1';
        return 'u';
    }
    return '1';
}

std::string Engine::classify_result(char v0, char v1, int g) {
    // score_probe reports timeouts as '0'; a confirmed '1' wins, bit 0 first.
    int winner = -1;
    if (v0 == '1')
        winner = 0;
    else if (v1 == '1')
        winner = 1;
    if (winner >= 0) {
        const auto class_bit = static_cast<unsigned>(winner) ^ static_cast<unsigned>(g);
        const std::string result(1, static_cast<char>('0' + static_cast<char>(class_bit)));
        return result;
    }
    // Both '0' results are a definite negative; 'u' is the only unavailable outcome.
    if (v0 == 'u' || v1 == 'u')
        return "u";
    return "bad";
}

char Engine::bit_pass(const std::string& ip,
                      int block,
                      int bit,
                      int slot,
                      double timeout_secs,
                      const std::atomic<bool>* cancel) const {
    for (int n = 0; n < 8; ++n) {
        if ((cancel != nullptr && cancel->load()) || should_stop())
            return 'u';
        const int j = (slot + n) % 32;
        const int port = block + bit * 4 + 8 * (j / 4) + (j % 4);
        const ProbeOutcome o = curl_.probe(cfg_, ip, port, timeout_secs, cancel);
        const char v = score_probe(o.http_code, o.exit_code);
        if (v == 'r')
            continue;
        return v;
    }
    return 'u';
}

std::string Engine::wanip() const {
    const CommandResult r = run_command({cfg_.ip_bin, "-4", "route", "get", "1.1.1.1"});
    if (!r.started)
        return "";
    const std::vector<std::string> tok = split_ws(r.out);
    for (std::size_t i = 0; i + 1 < tok.size(); ++i) {
        if (tok.at(i) == "src")
            return tok.at(i + 1);
    }
    return "";
}

std::optional<std::pair<int, int>> Engine::pick_pair(const std::string& ip) const {
    const std::vector<BlockState> usable = state_usable(cfg_.state_path);
    const int count = static_cast<int>(usable.size());
    if (count <= 0)
        return std::nullopt;
    const int oct = last_octet(ip);
    int mod = oct % count;
    if (mod < 0)
        mod += count;
    const int k = mod + 1;
    const BlockState& bs = usable.at(static_cast<std::size_t>(k - 1));
    return std::make_pair(bs.block, bs.g);
}

std::string Engine::classify_ip(const std::string& ip) const {
    if (should_stop())
        return "u";
    const std::optional<std::pair<int, int>> pair = pick_pair(ip);
    if (!pair)
        return "";
    if (should_stop())
        return "u";
    const int block = pair->first;
    const int g = pair->second;
    const int oct = last_octet(ip);
    const int64_t raw_slot = (static_cast<int64_t>(oct) * 7 + epoch_now()) % 32;
    const int base_slot = static_cast<int>(raw_slot < 0 ? raw_slot + 32 : raw_slot);
    const double wait_budget = std::max(0.2, cfg_.classify_timeout + 1.0);
    const int max_polls = static_cast<int>(wait_budget / 0.05) + 1;

    for (int attempt = 0; attempt < kClassifyAttempts; ++attempt) {
        if (should_stop())
            return "u";
        const int slot = (base_slot + attempt * 8) % 32;
        std::atomic<char> res0{'u'};
        std::atomic<char> res1{'u'};
        std::atomic<bool> done0{false};
        std::atomic<bool> done1{false};
        std::atomic<bool> cancel{false};

        std::thread t0([&]() {
            char v = 'u';
            if (!should_stop())
                v = bit_pass(ip, block, 0, slot, cfg_.classify_timeout, &cancel);
            res0.store(v);
            done0.store(true);
        });
        std::thread t1([&]() {
            char v = 'u';
            if (!should_stop())
                v = bit_pass(ip, block, 1, slot, cfg_.classify_timeout, &cancel);
            res1.store(v);
            done1.store(true);
        });

        int winner = -1;
        for (int i = 0; i < max_polls; ++i) {
            if (should_stop())
                break;
            const bool d0 = done0.load();
            const bool d1 = done1.load();
            if (d0 && res0.load() == '1') {
                winner = 0;
                break;
            }
            if (d1 && res1.load() == '1') {
                winner = 1;
                break;
            }
            if (d0 && d1)
                break;
            sleep_seconds(0.05);
        }

        cancel.store(true);
        t0.join();
        t1.join();
        if (should_stop())
            return "u";

        if (winner >= 0) {
            const auto class_bit = static_cast<unsigned>(winner) ^ static_cast<unsigned>(g);
            const std::string result(1, static_cast<char>('0' + static_cast<char>(class_bit)));
            return result;
        }
        const std::string result = classify_result(res0.load(), res1.load(), g);
        if (result != "bad")
            return result;
    }
    return "bad";
}

void Engine::ensure_table() {
    nft_.ensure_table();
    if (cfg_.steer)
        restore_ipmap();
    frontend_.restore_pin();
}

void Engine::table_delete() {
    nft_.delete_table();
}

void Engine::restore_ipmap() {
    if (!file_exists(cfg_.ipmap_path))
        return;
    const std::vector<std::string> e0 = nft_.set_ips("ytp0");
    const std::vector<std::string> e1 = nft_.set_ips("ytp1");
    if (!e0.empty() && !e1.empty())
        return;
    const std::vector<std::string> bad_list = nft_.set_ips("ytbad");

    std::string data;
    if (!read_file(cfg_.ipmap_path, data))
        return;

    struct Entry {
        std::string ip;
        int cls;
        int64_t ts;
    };

    std::vector<Entry> entries;
    const int64_t now = epoch_now();
    for (const std::string& line : split_lines(data)) {
        const std::vector<std::string> tok = split_ws(line);
        if (tok.size() < 3)
            continue;
        const std::string& ip = tok.at(0);
        if (!valid_ipv4(ip))
            continue;
        if (tok.at(1) != "0" && tok.at(1) != "1")
            continue;
        int64_t ts = 0;
        if (!parse_i64(tok.at(2), ts))
            continue;
        if (!(ts > now - 3600))
            continue;
        const int cls = tok.at(1).at(0) - '0';
        if ((cls == 0 && !e0.empty()) || (cls == 1 && !e1.empty()))
            continue;
        const auto it = std::ranges::find_if(entries, [&ip](const Entry& e) { return e.ip == ip; });
        if (it == entries.end()) {
            entries.push_back(Entry{.ip = ip, .cls = cls, .ts = ts});
        } else if (ts > it->ts) {
            it->ts = ts;
            it->cls = cls;
        }
    }
    int added = 0;
    for (const Entry& e : entries) {
        if (std::ranges::find(bad_list, e.ip) != bad_list.end())
            continue;
        nft_.add_element("yt4", e.ip);
        nft_.add_element(e.cls == 0 ? "ytp0" : "ytp1", e.ip);
        ++added;
    }
    if (added > 0)
        log_.write(join_parts({"restore ipmap added=", std::to_string(added)}));
}

void Engine::ipmap_prune() {
    ytsteer::ipmap_prune(cfg_.ipmap_path, epoch_now());
}

std::string Engine::first_unbad_ip() const {
    const std::vector<std::string> bad_list = nft_.set_ips("ytbad");
    const std::vector<std::string> four = nft_.set_ips("yt4");
    for (const std::string& ip : four) {
        if (std::ranges::find(bad_list, ip) == bad_list.end())
            return ip;
    }
    return "";
}

bool Engine::apply_rules(const std::string& wan) {
    if (wan.empty())
        return false;
    const std::vector<BlockState> usable = state_usable(cfg_.state_path);
    if (usable.empty()) {
        log_.write("apply: no usable blocks");
        return false;
    }
    const bool ok = nft_.apply_rules(wan, usable);
    if (!ok) {
        log_.write("apply: nft batch failed");
        return false;
    }
    log_.write(join_parts({"applied blocks=", std::to_string(usable.size()), " wan=", wan}));
    return true;
}

bool Engine::learn_g(const std::string& ip, int cls) {
    if (should_stop())
        return false;
    const std::string wan = wanip();
    if (should_stop())
        return false;
    const int64_t now = epoch_now();
    std::string text = "wan " + wan + "\nts " + std::to_string(now) + "\n";
    int slot = 0;
    int ok = 0;
    for (const int b : cfg_.blocks) {
        if (should_stop())
            return false;
        const char p0 = bit_pass(ip, b, 0, slot, cfg_.probe_timeout, &stop_);
        if (should_stop())
            return false;
        const char p1 = bit_pass(ip, b, 1, slot, cfg_.probe_timeout, &stop_);
        if (should_stop())
            return false;
        slot = (slot + 1) % 4;
        int mc = -1;
        if (p0 == '1' && p1 == '0')
            mc = 0;
        else if (p0 == '0' && p1 == '1')
            mc = 1;
        if (mc < 0) {
            text += std::to_string(b) + " 0 down\n";
        } else {
            const int g = static_cast<int>(static_cast<unsigned>(mc) ^ static_cast<unsigned>(cls));
            text += std::to_string(b) + " " + std::to_string(g) + " ok\n";
            ++ok;
        }
    }
    if (should_stop())
        return false;
    if (ok < 4) {
        log_.write(join_parts({"learn ip=",
                               ip,
                               " class=",
                               std::to_string(cls),
                               " ok_blocks=",
                               std::to_string(ok),
                               " rejected"}));
        return false;
    }
    write_file_atomic(cfg_.state_path, text);
    log_.write(join_parts(
        {"learn ip=", ip, " class=", std::to_string(cls), " ok_blocks=", std::to_string(ok)}));
    return true;
}

bool Engine::learn_candidates() {
    if (should_stop())
        return false;
    const auto try_candidate = [&](int cls, const std::string& ci) {
        if (ci.empty() || should_stop())
            return false;
        if (!learn_g(ci, cls))
            return false;
        if (should_stop())
            return false;
        nft_.add_element(cls == 0 ? "ytp0" : "ytp1", ci);
        ipmap_put(cfg_.ipmap_path, ci, cls, epoch_now());
        apply_rules(wanip());
        return true;
    };
    if (try_candidate(0, ref_ip(cfg_.ipmap_path, 0, epoch_now())))
        return true;
    if (should_stop())
        return false;
    if (try_candidate(1, ref_ip(cfg_.ipmap_path, 1, epoch_now())))
        return true;
    if (should_stop())
        return false;
    const std::string ip = first_unbad_ip();
    if (ip.empty() || should_stop())
        return false;
    nft_.flush_set("ytp0");
    nft_.flush_set("ytp1");
    write_file(cfg_.ipmap_path, "");
    log_.write("phase reset: no known-class edge, ipmap cleared");
    if (learn_g(ip, 0)) {
        if (should_stop())
            return false;
        nft_.add_element("ytp0", ip);
        ipmap_put(cfg_.ipmap_path, ip, 0, epoch_now());
        apply_rules(wanip());
        return true;
    }
    nft_.add_element("ytbad", ip);
    return false;
}

void Engine::discover(int slot) {
    if (should_stop())
        return;
    if (!lock_acquire(cfg_.tmp_dir, "disc", 30)) {
        if (!should_stop())
            write_file(cfg_.pending_path, "");
        return;
    }
    discover_inner(slot);
    lock_release(cfg_.tmp_dir, "disc");
}

void Engine::discover_inner(int) {
    if (should_stop())
        return;
    if (state_usable_count(cfg_.state_path) < 1)
        return;
    SetSnapshot snap;
    bool fresh = false;
    {
        const std::scoped_lock lk(snap_mutex_);
        if (snap_fresh_) {
            snap = snap_;
            snap_fresh_ = false;
            fresh = true;
        }
    }
    if (!fresh) {
        if (!nft_.snapshot_load(snap))
            return;
    }
    if (should_stop())
        return;
    if (snap.yt4.empty())
        return;
    const int64_t now = epoch_now();
    const std::vector<std::string> held = bad_hold_ips(cfg_.bad_path, now);
    std::vector<std::string> known;
    known.reserve(snap.ytp0.size() + snap.ytp1.size() + snap.ytbad.size());
    for (const std::string& x : snap.ytp0)
        known.push_back(x);
    for (const std::string& x : snap.ytp1)
        known.push_back(x);
    for (const std::string& x : snap.ytbad)
        known.push_back(x);

    std::vector<std::string> todo;
    for (const std::string& ip : snap.yt4) {
        if (should_stop())
            return;
        if (std::ranges::find(known, ip) != known.end())
            continue;
        if (std::ranges::find(held, ip) != held.end())
            continue;
        const std::optional<int> c = ipmap_class(cfg_.ipmap_path, ip, now);
        if (c) {
            const std::string cstr = std::to_string(*c);
            nft_.add_element(join_parts({"ytp", cstr}), ip);
            bad_clear(cfg_.bad_path, ip);
            log_.write(join_parts({"restore ip=", ip, " class=", cstr}));
            continue;
        }
        todo.push_back(ip);
    }
    if (should_stop())
        return;
    if (todo.empty()) {
        pending_.store(false);
        return;
    }
    const int total = static_cast<int>(todo.size());
    pending_.store(total > cfg_.max_ip);
    if (pending_.load())
        write_file(cfg_.pending_path, "");

    struct ClassifyResult {
        std::string ip;
        std::string cls;
        double elapsed = 0.0;
    };

    const int limit = std::min(total, cfg_.max_ip > 0 ? cfg_.max_ip : 0);
    std::vector<ClassifyResult> results(static_cast<std::size_t>(limit));
    std::vector<std::thread> threads;
    threads.reserve(static_cast<std::size_t>(limit));
    for (int i = 0; i < limit; ++i) {
        if (should_stop())
            break;
        results.at(static_cast<std::size_t>(i)).ip = todo.at(static_cast<std::size_t>(i));
        threads.emplace_back([this, i, &results]() {
            const double t0 = uptime_seconds();
            const std::string c = classify_ip(results.at(static_cast<std::size_t>(i)).ip);
            const double t1 = uptime_seconds();
            results.at(static_cast<std::size_t>(i)).cls = c;
            results.at(static_cast<std::size_t>(i)).elapsed = t1 - t0;
        });
    }
    for (std::thread& th : threads)
        th.join();
    if (should_stop())
        return;

    for (const ClassifyResult& r : results) {
        if (should_stop())
            return;
        const std::string c = r.cls.empty() ? std::string("bad") : r.cls;
        const std::string t = fmt_two(r.elapsed);
        if (c == "u") {
            pending_.store(true);
            write_file(cfg_.pending_path, "");
            log_.write(join_parts({"classify ip=", r.ip, " unavailable t=", t}));
        } else if (c == "bad") {
            if (bad_strike(cfg_.bad_path, r.ip, epoch_now())) {
                nft_.add_element("ytbad", r.ip);
                ipmap_drop(cfg_.ipmap_path, r.ip);
                log_.write(join_parts({"classify ip=", r.ip, " failed t=", t}));
            } else {
                pending_.store(true);
                write_file(cfg_.pending_path, "");
                log_.write(join_parts({"classify ip=", r.ip, " failed (retry) t=", t}));
            }
        } else {
            nft_.add_element(join_parts({"ytp", c}), r.ip);
            const int cls = c.at(0) - '0';
            ipmap_append(cfg_.ipmap_path, r.ip, cls, epoch_now());
            bad_clear(cfg_.bad_path, r.ip);
            log_.write(join_parts({"classify ip=", r.ip, " class=", c, " t=", t}));
        }
    }
}

void Engine::refresh(int slot) {
    if (should_stop())
        return;
    if (!cfg_.steer) {
        ensure_table();
        if (should_stop())
            return;
        const bool ok = nft_.apply_quic_rules();
        if (!cfg_.quic_block)
            log_.write("refresh steer=off quic=off");
        else
            log_.write(ok ? "refresh steer=off quic=ok" : "refresh steer=off quic=fail");
        return;
    }
    const std::string wan = wanip();
    if (should_stop())
        return;
    if (wan.empty()) {
        nft_.delete_table();
        log_.write("refresh: no wan, table removed");
        return;
    }
    bool need_apply = false;
    if (!nft_.table_exists())
        need_apply = true;
    if (should_stop())
        return;
    ensure_table();
    if (should_stop())
        return;
    if (!nft_.pre_has_numgen())
        need_apply = true;
    const std::string sw = state_wan(cfg_.state_path);
    if (should_stop())
        return;
    bool changed = false;
    int total = 0;
    int down = 0;
    if (!sw.empty() && sw != wan) {
        set_state_wan(cfg_.state_path, wan);
        changed = true;
        log_.write(join_parts({"refresh: wan changed ", sw, " -> ", wan}));
    }
    if (should_stop())
        return;
    std::string r0 = ref_ip(cfg_.ipmap_path, 0, epoch_now());
    std::string r1 = ref_ip(cfg_.ipmap_path, 1, epoch_now());
    if (r0.empty()) {
        const std::vector<std::string> v = nft_.set_ips("ytp0");
        if (!v.empty())
            r0 = v.front();
    }
    if (r1.empty()) {
        const std::vector<std::string> v = nft_.set_ips("ytp1");
        if (!v.empty())
            r1 = v.front();
    }
    if (!file_exists(cfg_.state_path))
        return;
    if (should_stop())
        return;
    bool a0 = true;
    bool a1 = true;
    for (const int b : cfg_.blocks) {
        if (should_stop())
            return;
        const std::optional<std::string> g_opt = state_g(cfg_.state_path, b);
        if (!g_opt || g_opt->empty())
            continue;
        int g = parse_int_default(*g_opt, 0);
        ++total;
        std::string ev0 = "skip";
        std::string ev1 = "skip";
        bool u0 = false;
        bool u1 = false;
        if (!r0.empty() && a0) {
            char x = bit_pass(r0, b, g, slot, cfg_.probe_timeout, &stop_);
            if (should_stop())
                return;
            if (x == '1') {
                ev0 = "same";
            } else if (x == 'u') {
                u0 = true;
                ev0 = "none";
            } else {
                x = bit_pass(r0, b, 1 - g, slot, cfg_.probe_timeout, &stop_);
                if (should_stop())
                    return;
                if (x == '1') {
                    ev0 = "flip";
                } else if (x == 'u') {
                    u0 = true;
                    ev0 = "none";
                } else {
                    ev0 = "none";
                }
            }
        }
        if (!r1.empty() && a1) {
            char x = bit_pass(r1, b, 1 - g, slot, cfg_.probe_timeout, &stop_);
            if (should_stop())
                return;
            if (x == '1') {
                ev1 = "same";
            } else if (x == 'u') {
                u1 = true;
                ev1 = "none";
            } else {
                x = bit_pass(r1, b, g, slot, cfg_.probe_timeout, &stop_);
                if (should_stop())
                    return;
                if (x == '1') {
                    ev1 = "flip";
                } else if (x == 'u') {
                    u1 = true;
                    ev1 = "none";
                } else {
                    ev1 = "none";
                }
            }
        }
        if (should_stop())
            return;
        if (ev0 == "flip" && ev1 == "flip") {
            g = 1 - g;
            state_set(cfg_.state_path, b, g, "ok");
            changed = true;
            log_.write(join_parts(
                {"block=", std::to_string(b), " flip g=", std::to_string(g), " (both refs)"}));
        } else if (ev0 == "flip" && ev1 == "same") {
            log_.write(join_parts({"reclass ref=", r0, " 0->1"}));
            nft_.delete_element("ytp0", r0);
            nft_.add_element("ytp1", r0);
            ipmap_put(cfg_.ipmap_path, r0, 1, epoch_now());
            a0 = false;
        } else if (ev0 == "same" && ev1 == "flip") {
            log_.write(join_parts({"reclass ref=", r1, " 1->0"}));
            nft_.delete_element("ytp1", r1);
            nft_.add_element("ytp0", r1);
            ipmap_put(cfg_.ipmap_path, r1, 0, epoch_now());
            a1 = false;
        } else if (ev0 == "flip" && (ev1 == "skip" || ev1 == "none")) {
            g = 1 - g;
            state_set(cfg_.state_path, b, g, "ok");
            changed = true;
            log_.write(join_parts(
                {"block=", std::to_string(b), " flip g=", std::to_string(g), " (single ref)"}));
        } else if (ev0 == "none" && ev1 == "none") {
            if (u0 || u1) {
                log_.write(join_parts({"block=", std::to_string(b), " probe unavailable"}));
            } else {
                const std::optional<std::string> st = state_status(cfg_.state_path, b);
                if (st && *st == "ok") {
                    log_.write(join_parts({"block=", std::to_string(b), " down"}));
                    changed = true;
                }
                state_set(cfg_.state_path, b, g, "down");
                ++down;
            }
        } else if (ev0 == "same" || ev1 == "same") {
            const std::optional<std::string> st = state_status(cfg_.state_path, b);
            if (!(st && *st == "ok")) {
                state_set(cfg_.state_path, b, g, "ok");
                changed = true;
                log_.write(join_parts({"block=", std::to_string(b), " up"}));
            }
        }
    }
    if (should_stop())
        return;
    if (total > 0 && down == total) {
        const std::string ip = first_unbad_ip();
        if (should_stop())
            return;
        if (!ip.empty() && ip != r0 && ip != r1) {
            const std::string c = classify_ip(ip);
            if (should_stop())
                return;
            if (c == "0" || c == "1") {
                nft_.add_element(join_parts({"ytp", c}), ip);
                ipmap_put(cfg_.ipmap_path, ip, c.at(0) - '0', epoch_now());
                log_.write(join_parts({"refs dead, new ref=", ip, " class=", c}));
                return;
            }
        }
        nft_.delete_table();
        log_.write("WATCHDOG all blocks down, table removed");
        return;
    }
    if (should_stop())
        return;
    const int n = state_usable_count(cfg_.state_path);
    if (n < 1) {
        nft_.delete_table();
        log_.write("WATCHDOG no usable blocks, table removed");
        return;
    }
    if (should_stop())
        return;
    if (changed || need_apply)
        apply_rules(wan);
    if (should_stop())
        return;
    log_.write(join_parts({"refresh ok=",
                           std::to_string(n),
                           " down=",
                           std::to_string(down),
                           " changed=",
                           changed ? "1" : "0"}));
}

std::string Engine::monitor_pid_path() const {
    return runtime_base(cfg_) + ".mon.pid";
}

std::string Engine::fifo_path() const {
    return runtime_base(cfg_) + ".fifo";
}

void Engine::bg_refresh(int slot) {
    const std::scoped_lock lk(bg_mutex_);
    if (bg_running_.load() || should_stop())
        return;
    if (bg_thread_.joinable())
        bg_thread_.join();
    bg_running_.store(true);
    bg_thread_ = std::thread([this, slot]() {
        try {
            refresh(slot);
            if (!should_stop()) {
                ipmap_prune();
                if (!should_stop())
                    frontend_.check(&stop_);
            }
        } catch (...) {
            bg_running_.store(false);
            return;
        }
        bg_running_.store(false);
    });
}

bool Engine::should_stop() const {
    return stop_.load(std::memory_order_relaxed)
           || signal_stop_flag().load(std::memory_order_relaxed);
}

void Engine::sleep_interruptible(double seconds) const {
    double remaining = seconds;
    while (remaining > 0.0 && !should_stop()) {
        const double chunk = remaining < 0.05 ? remaining : 0.05;
        sleep_seconds(chunk);
        remaining -= chunk;
    }
}

void Engine::stop_monitor_child(int pid) {
    if (pid <= 0)
        return;
    kill(pid, SIGTERM);
    bool reaped = false;
    for (int i = 0; i < 20; ++i) {
        int st = 0;
        const pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid || (r < 0 && errno == ECHILD)) {
            reaped = true;
            break;
        }
        sleep_seconds(0.025);
    }
    if (!reaped) {
        kill(pid, SIGKILL);
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
        }
    }
}

void Engine::watch_events() {
    const std::string prefix = join_parts({"add element inet ", cfg_.table, " yt4 "});
    std::vector<char> bin(cfg_.nft_bin.begin(), cfg_.nft_bin.end());
    bin.push_back('\0');
    std::vector<char> monitor_arg = {'m', 'o', 'n', 'i', 't', 'o', 'r', '\0'};
    while (!should_stop()) {
        std::array<int, 2> sv = {-1, -1};
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv.data()) != 0) {
            sleep_interruptible(2.0);
            continue;
        }
        const pid_t pid = fork();
        if (pid < 0) {
            close(sv.at(0));
            close(sv.at(1));
            sleep_interruptible(2.0);
            continue;
        }
        if (pid == 0) {
            close(sv.at(0));
            if (dup2(sv.at(1), STDOUT_FILENO) < 0)
                _exit(127);
            close(sv.at(1));

            const auto silence_stderr = [] {
                const int devfd = open("/dev/null", O_WRONLY, 0);
                if (devfd < 0)
                    return;
                const int dup_rc = dup2(devfd, STDERR_FILENO);
                const int close_rc = close(devfd);
                if (dup_rc < 0 || close_rc != 0)
                    return;
            };
            silence_stderr();
            std::array<char*, 3> argv = {bin.data(), monitor_arg.data(), nullptr};
            execvp(bin.data(), argv.data());
            _exit(127);
        }
        close(sv.at(1));
        const int rfd = sv.at(0);
        const int child = static_cast<int>(pid);
        monitor_pid_.store(child);
        std::string pid_text = std::to_string(static_cast<long long>(pid));
        pid_text.push_back('\n');
        write_file(monitor_pid_path(), pid_text);

        std::string buf;
        bool eof = false;
        while (!should_stop() && !eof) {
            struct pollfd pfd{};
            pfd.fd = rfd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            const int pr = poll(&pfd, 1, 200);
            if (pr < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (pr == 0)
                continue;
            const auto rev_bits = static_cast<unsigned>(pfd.revents);
            if ((rev_bits
                 & (static_cast<unsigned>(POLLIN) | static_cast<unsigned>(POLLHUP)
                    | static_cast<unsigned>(POLLERR)))
                != 0U) {
                for (;;) {
                    std::array<char, 4096> tmp{};
                    const ssize_t r = recv(rfd, tmp.data(), tmp.size(), MSG_DONTWAIT);
                    if (r > 0) {
                        buf.append(tmp.data(), static_cast<std::size_t>(r));
                        std::size_t nl = 0;
                        while ((nl = buf.find('\n')) != std::string::npos) {
                            std::string line = buf.substr(0, nl);
                            if (!line.empty() && line.back() == '\r')
                                line.pop_back();
                            buf.erase(0, nl + 1);
                            if (line.starts_with(prefix))
                                discover(0);
                            if (should_stop())
                                break;
                        }
                    } else if (r == 0) {
                        eof = true;
                        break;
                    } else {
                        if (errno == EINTR)
                            continue;
                        if (errno == EAGAIN || errno == EWOULDBLOCK)
                            break;
                        eof = true;
                        break;
                    }
                }
            }
        }
        close(rfd);
        stop_monitor_child(child);
        monitor_pid_.store(-1);
        remove_file(monitor_pid_path());
        if (should_stop())
            break;
        sleep_interruptible(2.0);
    }
}

void Engine::daemon() {
    signal_stop_flag().store(false, std::memory_order_relaxed);
    stop_.store(false);
    signal_stop_target().pointer.store(&stop_, std::memory_order_relaxed);
    (void)std::signal(SIGTERM, signal_handler);
    (void)std::signal(SIGINT, signal_handler);
    ensure_table();
    if (!cfg_.steer) {
        const bool quic_ok = nft_.apply_quic_rules();
        if (!cfg_.quic_block)
            log_.write("daemon start (steer=off, quic=off)");
        else if (quic_ok)
            log_.write("daemon start (steer=off)");
        else
            log_.write("daemon start (steer=off, quic apply failed)");
        frontend_.check(&stop_);
        int tick = 0;
        while (!should_stop()) {
            sleep_interruptible(static_cast<double>(cfg_.loop_secs));
            if (should_stop())
                break;
            ++tick;
            if (cfg_.quic_block && !nft_.pre_has_quic_reject()) {
                ensure_table();
                if (nft_.apply_quic_rules())
                    log_.write("table recreated (steer=off)");
            }
            if (cfg_.refresh_ticks > 0 && (tick % cfg_.refresh_ticks) == 0) {
                frontend_.check(&stop_);
            }
        }
        stop_.store(true);
        lock_release(cfg_.tmp_dir, "front");
        clear_signal_stop_target(&stop_);
        return;
    }
    log_.write("daemon start");
    frontend_.check(&stop_);

    watch_thread_ = std::thread([this]() {
        try {
            watch_events();
        } catch (...) {
            return;
        }
    });

    std::string wan = wanip();
    if (!wan.empty() && state_usable_count(cfg_.state_path) >= 1) {
        restore_ipmap();
        if (apply_rules(wan))
            log_.write("state loaded, no learn");
        refresh(0);
    }
    int tick = 0;
    while (!should_stop()) {
        wan = wanip();
        if (should_stop())
            break;
        if (wan.empty()) {
            nft_.delete_table();
            sleep_interruptible(static_cast<double>(cfg_.loop_secs));
            continue;
        }
        const int n = state_usable_count(cfg_.state_path);
        if (n < 1 && state_blocks_count(cfg_.state_path) == 0) {
            learn_candidates();
            if (should_stop())
                break;
        }
        if (file_exists(cfg_.pending_path)) {
            remove_file(cfg_.pending_path);
            sleep_interruptible(0.3);
        } else if (pending_.load()) {
            sleep_interruptible(0.3);
        } else {
            sleep_interruptible(static_cast<double>(cfg_.loop_secs));
        }
        if (should_stop())
            break;
        wan = wanip();
        if (should_stop())
            break;
        if (wan.empty()) {
            nft_.delete_table();
            continue;
        }
        ++tick;
        if (cfg_.refresh_ticks > 0 && (tick % cfg_.refresh_ticks) == 0) {
            bg_refresh((tick / cfg_.refresh_ticks) % 4);
        }
        SetSnapshot snap;
        if (nft_.snapshot_load(snap)) {
            const std::scoped_lock lk(snap_mutex_);
            snap_ = std::move(snap);
            snap_fresh_ = true;
        } else {
            ensure_table();
            log_.write("table recreated");
            restore_ipmap();
            const std::string w = wanip();
            if (!w.empty() && state_usable_count(cfg_.state_path) >= 1) {
                apply_rules(w);
            }
            SetSnapshot snap2;
            const bool loaded = nft_.snapshot_load(snap2);
            const std::scoped_lock lk(snap_mutex_);
            if (loaded) {
                snap_ = std::move(snap2);
                snap_fresh_ = true;
            } else {
                snap_fresh_ = false;
            }
        }
        discover(tick);
        {
            const std::scoped_lock lk(snap_mutex_);
            snap_fresh_ = false;
        }
    }

    stop_.store(true);
    const int mp = monitor_pid_.load();
    if (mp > 0)
        kill(mp, SIGTERM);
    if (watch_thread_.joinable())
        watch_thread_.join();
    if (bg_thread_.joinable())
        bg_thread_.join();
    lock_release(cfg_.tmp_dir, "disc");
    lock_release(cfg_.tmp_dir, "front");
    remove_file(cfg_.pending_path);
    remove_file(monitor_pid_path());
    remove_file(fifo_path());
    clear_signal_stop_target(&stop_);
}

}  // namespace ytsteer
