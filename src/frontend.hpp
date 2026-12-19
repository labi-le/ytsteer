#pragma once

#include "core.hpp"
#include "net.hpp"
#include "state.hpp"

#include <atomic>
#include <string>
#include <vector>

namespace ytsteer {

class Frontend {
public:
    Frontend(const Config& cfg, Logger& log, Nft& nft, CurlClient& curl);
    [[nodiscard]] std::string current() const;
    void pin(const std::string& ip) const;
    void restore_pin() const;
    [[nodiscard]] bool probe_ip(const std::string& ip,
                                const std::atomic<bool>* cancel = nullptr) const;
    [[nodiscard]] std::vector<std::string>
    candidates(const std::atomic<bool>* cancel = nullptr) const;
    bool write_conf(const std::string& ip, bool& changed) const;
    bool install(const std::string& ip);
    bool rotate(const std::string& old_ip, const std::atomic<bool>* cancel = nullptr);
    void check(const std::atomic<bool>* cancel = nullptr);

private:
    Config cfg_;
    Logger* log_;
    Nft* nft_;
    CurlClient* curl_;
};

}  // namespace ytsteer
