#pragma once

#include "core.hpp"
#include "state.hpp"

#include <atomic>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace ytsteer {
struct ProbeOutcome {
    std::string http_code;
    int exit_code = 0;
    double total_time = 0.0;
};

class CurlClient {
public:
    CurlClient() = default;
    CurlClient(const CurlClient&) = delete;
    CurlClient& operator=(const CurlClient&) = delete;
    CurlClient(CurlClient&&) = delete;
    CurlClient& operator=(CurlClient&&) = delete;
    virtual ~CurlClient() = default;
    virtual ProbeOutcome probe(const Config& cfg,
                               const std::string& ip,
                               int local_port,
                               double timeout_secs,
                               const std::atomic<bool>* cancel = nullptr) const;
    [[nodiscard]] bool frontend_probe_ip(const std::string& ip,
                                         const Config& cfg,
                                         const std::atomic<bool>* cancel = nullptr) const;
    [[nodiscard]] std::vector<std::string> doh_resolve_a(const std::string& host,
                                                         const Config& cfg) const;
};

struct SetSnapshot {
    std::vector<std::string> yt4;
    std::vector<std::string> ytp0;
    std::vector<std::string> ytp1;
    std::vector<std::string> ytbad;
    std::vector<std::string> ytui;
    std::vector<std::string> ytui_pin;
};

class Nft {
public:
    explicit Nft(const Config& cfg);
    void ensure_table() const;
    void delete_table() const;
    bool table_exists() const;
    bool pre_has_numgen() const;
    bool pre_has_quic_reject() const;
    std::vector<std::string> set_ips(const std::string& set_name) const;
    void add_element(const std::string& set_name, const std::string& ip) const;
    void delete_element(const std::string& set_name, const std::string& ip) const;
    void flush_set(const std::string& set_name) const;
    bool snapshot_load(SetSnapshot& snap) const;
    bool apply_rules(const std::string& wan, const std::vector<BlockState>& usable) const;
    bool apply_quic_rules() const;
    std::string list_table_combined() const;

private:
    Config cfg_;
    mutable std::mutex mutex_;
};

std::vector<std::string> extract_ipv4(const std::string& text);
}  // namespace ytsteer
