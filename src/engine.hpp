#pragma once
#include "core.hpp"
#include "frontend.hpp"
#include "net.hpp"
#include "state.hpp"

#include <atomic>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace ytsteer {
class Engine {
public:
    Engine(const Config& cfg, Logger& log, Nft& nft, CurlClient& curl, Frontend& frontend);
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;
    Engine(Engine&&) = delete;
    Engine& operator=(Engine&&) = delete;
    ~Engine();
    static char score_probe(const std::string& http_code, int curl_exit_code);
    static std::string classify_result(char v0, char v1, int g);
    char bit_pass(const std::string& ip,
                  int block,
                  int bit,
                  int slot,
                  double timeout_secs,
                  const std::atomic<bool>* cancel = nullptr) const;
    [[nodiscard]] std::optional<std::pair<int, int>> pick_pair(const std::string& ip) const;
    [[nodiscard]] std::string classify_ip(const std::string& ip) const;
    void ensure_table();
    void table_delete();
    void restore_ipmap();
    void ipmap_prune();
    [[nodiscard]] std::string first_unbad_ip() const;
    bool apply_rules(const std::string& wan);
    bool learn_g(const std::string& ip, int cls);
    bool learn_candidates();
    void discover(int slot);
    void refresh(int slot);
    void bg_refresh(int slot);
    void daemon();

private:
    Config cfg_;
    Logger& log_;
    Nft& nft_;
    CurlClient& curl_;
    Frontend& frontend_;
    std::mutex snap_mutex_;
    SetSnapshot snap_;
    bool snap_fresh_ = false;
    std::atomic<bool> pending_{false};
    std::atomic<bool> stop_{false};
    std::mutex bg_mutex_;
    std::atomic<bool> bg_running_{false};
    std::thread bg_thread_;
    std::thread watch_thread_;
    std::atomic<int> monitor_pid_{-1};

    [[nodiscard]] bool should_stop() const;
    void sleep_interruptible(double seconds) const;
    [[nodiscard]] std::string wanip() const;
    [[nodiscard]] std::string monitor_pid_path() const;
    [[nodiscard]] std::string fifo_path() const;
    void discover_inner(int slot);
    void watch_events();
    void stop_monitor_child(int pid);
};
}  // namespace ytsteer
