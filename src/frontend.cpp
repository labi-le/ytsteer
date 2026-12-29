#include "frontend.hpp"

#include <cctype>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>

namespace ytsteer {

namespace {

Config copy_config(const Config& cfg) {
    return cfg;
}

bool is_ipv4(const std::string& s) {
    std::size_t pos = 0;
    for (int octet = 0; octet < 4; ++octet) {
        if (pos >= s.size()) {
            return false;
        }
        const std::size_t start = pos;
        int value = 0;
        while (pos < s.size() && s.at(pos) >= '0' && s.at(pos) <= '9') {
            value = value * 10 + (s.at(pos) - '0');
            if (value > 255) {
                return false;
            }
            ++pos;
        }
        if (pos == start) {
            return false;
        }
        if (octet < 3) {
            if (pos >= s.size() || s.at(pos) != '.') {
                return false;
            }
            ++pos;
        }
    }
    return pos == s.size();
}

bool cancelled(const std::atomic<bool>* cancel) {
    return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

std::vector<std::string> tokens(const std::string& line) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && std::isspace(static_cast<unsigned char>(line.at(i)))) {
            ++i;
        }
        const std::size_t start = i;
        while (i < line.size() && !std::isspace(static_cast<unsigned char>(line.at(i)))) {
            ++i;
        }
        if (i > start) {
            out.push_back(line.substr(start, i - start));
        }
    }
    return out;
}

struct FrontLock {
    std::string tmp_dir;
    bool held = false;

    FrontLock(std::string dir, bool is_held)
        : tmp_dir(std::move(dir)),
          held(is_held) {}

    FrontLock(const FrontLock&) = delete;
    FrontLock& operator=(const FrontLock&) = delete;
    FrontLock(FrontLock&&) = delete;
    FrontLock& operator=(FrontLock&&) = delete;

    ~FrontLock() {
        if (held) {
            lock_release(tmp_dir, "front");
        }
    }
};

}  // namespace

Frontend::Frontend(const Config& cfg, Logger& log, Nft& nft, CurlClient& curl)
    : cfg_(copy_config(cfg)),
      log_(&log),
      nft_(&nft),
      curl_(&curl) {}

std::string Frontend::current() const {
    return frontend_current(cfg_.frontend_state_path);
}

void Frontend::pin(const std::string& ip) const {
    if (ip.empty()) {
        return;
    }
    nft_->flush_set("ytui_pin");
    nft_->add_element("ytui_pin", ip);
}

void Frontend::restore_pin() const {
    const std::string ip = current();
    if (ip.empty()) {
        return;
    }
    pin(ip);
}

bool Frontend::probe_ip(const std::string& ip, const std::atomic<bool>* cancel) const {
    if (ip.empty() || cancelled(cancel)) {
        return false;
    }
    return curl_->frontend_probe_ip(ip, cfg_, cancel);
}

std::vector<std::string> Frontend::candidates(const std::atomic<bool>* cancel) const {
    std::vector<std::string> out;
    const auto append_unique = [&out](const std::string& ip) {
        if (ip.empty() || !is_ipv4(ip)) {
            return;
        }
        for (const auto& seen : out) {
            if (seen == ip) {
                return;
            }
        }
        out.push_back(ip);
    };
    for (const auto& host : cfg_.frontend_discover) {
        if (cancelled(cancel)) {
            return out;
        }
        const CommandResult res = run_command({cfg_.nslookup_bin, host, "127.0.0.1"});
        if (cancelled(cancel)) {
            return out;
        }
        std::vector<std::string> found;
        std::size_t pos = 0;
        while (pos <= res.out.size()) {
            const std::size_t nl = res.out.find('\n', pos);
            const std::string line =
                res.out.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
            std::vector<std::string> toks = tokens(line);
            if (toks.size() >= 2 && toks.at(0) == "Address:" && is_ipv4(toks.at(1))) {
                found.push_back(toks.at(1));
            }
            if (nl == std::string::npos) {
                break;
            }
            pos = nl + 1;
        }
        if (found.empty()) {
            if (cancelled(cancel)) {
                return out;
            }
            found = curl_->doh_resolve_a(host, cfg_);
            if (cancelled(cancel)) {
                return out;
            }
        }
        for (const auto& ip : found) {
            if (cancelled(cancel)) {
                return out;
            }
            append_unique(ip);
        }
    }
    return out;
}

bool Frontend::write_conf(const std::string& ip, bool& changed) const {
    changed = false;
    std::string existing;
    if (!read_file(cfg_.dnsmasq_conf_path, existing)) {
        return false;
    }
    const std::string updated = transform_dnsmasq_conf(existing, ip, cfg_);
    changed = (updated != existing);
    if (!changed) {
        return true;
    }
    const std::string temp = cfg_.tmp_dir + "/dnsmasq.conf.ytsteer." + std::to_string(getpid());
    if (!write_file(temp, updated, 0644)) {
        remove_file(temp);
        return false;
    }
    const CommandResult test = run_command({cfg_.dnsmasq_bin, "--test", "-C", temp});
    if (test.exit_code != 0) {
        remove_file(temp);
        log_->write("frontend bad dnsmasq config ip=" + ip);
        return false;
    }
    if (!write_file_atomic(cfg_.dnsmasq_conf_path, updated, 0644)) {
        remove_file(temp);
        return false;
    }
    remove_file(temp);
    return true;
}

bool Frontend::install(const std::string& ip) {
    if (ip.empty()) {
        return false;
    }
    bool changed = false;
    if (!write_conf(ip, changed)) {
        return false;
    }
    if (current() != ip) {
        write_file_atomic(cfg_.frontend_state_path, ip + "\n", 0644);
    }
    pin(ip);
    if (changed) {
        run_command_quiet({cfg_.dnsmasq_init_path, "restart"});
        log_->write("frontend dnsmasq restarted ip=" + ip);
    }
    return true;
}

bool Frontend::rotate(const std::string& old_ip, const std::atomic<bool>* cancel) {
    if (cancelled(cancel)) {
        return false;
    }
    std::string new_ip;
    int n = 0;
    for (const auto& ip : candidates(cancel)) {
        if (cancelled(cancel)) {
            return false;
        }
        if (ip == old_ip) {
            continue;
        }
        ++n;
        if (n > 16) {
            break;
        }
        if (probe_ip(ip, cancel)) {
            new_ip = ip;
            break;
        }
        if (cancelled(cancel)) {
            return false;
        }
    }
    if (cancelled(cancel)) {
        return false;
    }
    if (new_ip.empty()) {
        log_->write("frontend no candidate old=" + (old_ip.empty() ? std::string("none") : old_ip));
        return false;
    }
    if (!install(new_ip)) {
        return false;
    }
    frontend_set_fails(cfg_.frontend_fails_path, 0);
    log_->write("frontend switch old=" + (old_ip.empty() ? std::string("none") : old_ip)
                + " new=" + new_ip);
    return true;
}

void Frontend::check(const std::atomic<bool>* cancel) {
    if (cancelled(cancel)) {
        return;
    }
    FrontLock guard(cfg_.tmp_dir, false);
    if (!lock_acquire(cfg_.tmp_dir, "front", 120)) {
        log_->write("frontend check busy");
        return;
    }
    guard.held = true;
    if (cancelled(cancel)) {
        return;
    }
    const std::string cur = current();
    if (cancelled(cancel)) {
        return;
    }
    if (cur.empty()) {
        log_->write("frontend no state");
        rotate("", cancel);
        return;
    }
    const bool up = probe_ip(cur, cancel);
    if (cancelled(cancel)) {
        return;
    }
    if (up) {
        const int f = frontend_fails(cfg_.frontend_fails_path);
        if (f != 0) {
            frontend_set_fails(cfg_.frontend_fails_path, 0);
            log_->write("frontend up ip=" + cur);
        }
        install(cur);
        return;
    }
    const int f = frontend_fails(cfg_.frontend_fails_path) + 1;
    frontend_set_fails(cfg_.frontend_fails_path, f);
    log_->write("frontend dead ip=" + cur + " fails=" + std::to_string(f));
    if (f >= 2) {
        rotate(cur, cancel);
    } else if (!cancelled(cancel)) {
        pin(cur);
    }
}

}  // namespace ytsteer
