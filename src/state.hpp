#pragma once

#include "core.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ytsteer {

struct BlockState {
    int block;
    int g;
};

struct IpMapEntry {
    std::string ip;
    int cls;
    int64_t ts;
};

std::string state_wan(const std::string& path);
std::optional<std::string> state_g(const std::string& path, int block);
std::optional<std::string> state_status(const std::string& path, int block);
std::vector<BlockState> state_usable(const std::string& path);
int state_blocks_count(const std::string& path);
int state_usable_count(const std::string& path);
void state_set(const std::string& path, int block, int g, const std::string& status);
void set_state_wan(const std::string& path, const std::string& wan);

std::optional<int> ipmap_class(const std::string& path, const std::string& ip, int64_t now);
void ipmap_append(const std::string& path, const std::string& ip, int cls, int64_t now);
void ipmap_put(const std::string& path, const std::string& ip, int cls, int64_t now);
void ipmap_drop(const std::string& path, const std::string& ip);
std::string ref_ip(const std::string& path, int cls, int64_t now);
void ipmap_prune(const std::string& path, int64_t now);

inline constexpr double kBadRetryBackoffSeconds = 2.0;

bool bad_strike(const std::string& path, const std::string& ip, int64_t now);
void bad_clear(const std::string& path, const std::string& ip);
std::vector<std::string> bad_hold_ips(const std::string& path, int64_t now);

std::string frontend_current(const std::string& path);
int frontend_fails(const std::string& path);
void frontend_set_fails(const std::string& path, int fails);

std::string
transform_dnsmasq_conf(const std::string& existing, const std::string& ip, const Config& cfg);
std::string strip_dnsmasq_conf(const std::string& existing, const Config& cfg);

}  // namespace ytsteer
