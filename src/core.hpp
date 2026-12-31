#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace ytsteer {

struct Config {
    std::string table = "ytsteer";
    std::string self_path = "/usr/bin/ytsteer";
    std::string init_path = "/etc/init.d/ytsteer";
    std::string log_path = "/var/log/ytsteer.log";
    std::string state_path = "/root/ytsteer.state";
    std::string ipmap_path = "/root/ytsteer.ipmap";
    std::string bad_path = "/root/ytsteer.bad";
    std::string frontend_state_path = "/root/ytsteer.frontend";
    std::string frontend_fails_path = "/tmp/ytsteer.frontend.fails";
    std::string frontend_legacy_conf_path = "/etc/ytsteer-frontend.conf";
    std::string dnsmasq_conf_path = "/etc/dnsmasq.conf";
    std::string dnsmasq_init_path = "/etc/init.d/dnsmasq";
    std::string tmp_dir = "/tmp";
    std::string pending_path = "/tmp/ytsteer.pending";
    std::string lan = "192.168.1.0/24";
    std::string lan_if = "br-lan";
    std::string wan_if = "wan";
    std::string sni = "steer.googlevideo.com";
    std::vector<int> blocks = {51200,
                               51264,
                               51328,
                               51392,
                               51456,
                               51520,
                               51584,
                               51648,
                               51712,
                               51776,
                               51840,
                               51904,
                               51968,
                               52032,
                               52096,
                               52160};
    int loop_secs = 2;
    int refresh_ticks = 30;
    int max_ip = 8;
    double probe_timeout = 2.0;
    double classify_timeout = 2.0;
    bool steer = true;
    bool quic_block = true;
    std::string nft_bin = "nft";
    std::string ip_bin = "ip";
    std::string nslookup_bin = "nslookup";
    std::string dnsmasq_bin = "dnsmasq";
    std::string frontend_begin = "# ytsteer-frontend begin";
    std::string frontend_end = "# ytsteer-frontend end";
    std::vector<std::string> frontend_hosts = {"youtube.com",
                                               "youtubei.googleapis.com",
                                               "youtube.googleapis.com",
                                               "youtubeembeddedplayer.googleapis.com",
                                               "jnn-pa.googleapis.com"};
    std::vector<std::string> frontend_probe_hosts = {"www.youtube.com", "youtubei.googleapis.com"};
    std::vector<std::string> frontend_discover = {"s.ytimg.com",
                                                  "yt3.ggpht.com",
                                                  "youtube-ui.l.google.com",
                                                  "wide-youtube.l.google.com",
                                                  "i.ytimg.com",
                                                  "www.gstatic.com",
                                                  "www.google.com",
                                                  "play.googleapis.com"};
    static Config from_env();
};

struct CommandResult {
    int exit_code = -1;
    bool started = false;
    std::string out;
    std::string err;
};

class Logger {
public:
    explicit Logger(std::string path);
    void write(const std::string& message);

private:
    std::string path_;
    std::mutex mutex_;
};

std::string log_now();
int64_t epoch_now();
double uptime_seconds();
CommandResult run_command(const std::vector<std::string>& args, const std::string& stdin_data = "");
bool run_command_quiet(const std::vector<std::string>& args);
bool read_file(const std::string& path, std::string& out);
bool file_exists(const std::string& path);
bool write_file(const std::string& path, const std::string& data, unsigned int mode = 0644);
bool write_file_atomic(const std::string& path, const std::string& data, unsigned int mode = 0644);
bool remove_file(const std::string& path);
bool lock_acquire(const std::string& tmp_dir, const std::string& name, int stale_secs);
void lock_release(const std::string& tmp_dir, const std::string& name);
void sleep_seconds(double seconds);

}  // namespace ytsteer
