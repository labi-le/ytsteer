#include "commands.hpp"

#include "core.hpp"
#include "engine.hpp"
#include "frontend.hpp"
#include "net.hpp"
#include "state.hpp"

#include <array>
#include <climits>
#include <cstdio>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace ytsteer {
namespace {

bool has_exact_line(const std::string& content, const std::string& needle) {
    size_t pos = 0;
    while (pos < content.size()) {
        const size_t nl = content.find('\n', pos);
        if (nl == std::string::npos) {
            return content.compare(pos, content.size() - pos, needle) == 0;
        }
        if (nl - pos == needle.size() && content.compare(pos, needle.size(), needle) == 0) {
            return true;
        }
        pos = nl + 1;
    }
    return false;
}

void append_line(std::string& content, const std::string& line) {
    if (!content.empty() && content.back() != '\n') {
        content.push_back('\n');
    }
    content += line;
    content.push_back('\n');
}

void dnsmasq_on(const Config& cfg, Logger& log) {
    const std::string l1 = "nftset=/googlevideo.com/4#inet#" + cfg.table + "#yt4";
    const std::string l2 =
        "nftset=/youtube.com/youtubei.googleapis.com/ytimg.com/ggpht.com/youtu.be/4#inet#"
        + cfg.table + "#ytui";
    std::string content;
    const bool exists = read_file(cfg.dnsmasq_conf_path, content);
    const bool need1 = !has_exact_line(content, l1);
    const bool need2 = !has_exact_line(content, l2);
    if (!need1 && !need2) {
        return;
    }
    if (exists) {
        write_file(cfg.dnsmasq_conf_path + ".ytsteer.bak", content);
    }
    if (need1) {
        append_line(content, l1);
    }
    if (need2) {
        append_line(content, l2);
    }
    write_file(cfg.dnsmasq_conf_path, content);
    run_command_quiet({cfg.dnsmasq_init_path, "restart"});
    log.write("dnsmasq nftset enabled");
}

void dnsmasq_off(const Config& cfg, Logger& log) {
    std::string content;
    if (read_file(cfg.dnsmasq_conf_path, content)) {
        const std::string updated = strip_dnsmasq_conf(content, cfg);
        write_file(cfg.dnsmasq_conf_path, updated);
    }
    remove_file(cfg.frontend_legacy_conf_path);
    run_command_quiet({cfg.dnsmasq_init_path, "restart"});
    log.write("dnsmasq nftset disabled");
}

void seed(const Config& cfg, const std::string& host) {
    if (host.empty()) {
        return;
    }
    run_command({cfg.nslookup_bin, host, "127.0.0.1"});
}

bool install_self(const Config& cfg, const std::string& source_path) {
    std::string running_path = source_path;
    std::array<char, PATH_MAX> exe_path{};
    const ssize_t exe_len = ::readlink("/proc/self/exe", exe_path.data(), exe_path.size());
    if (exe_len > 0 && static_cast<size_t>(exe_len) < exe_path.size()) {
        const auto len = static_cast<size_t>(exe_len);
        running_path.assign(exe_path.data(), len);
    }
    if (running_path == cfg.self_path) {
        return ::chmod(cfg.self_path.c_str(), static_cast<mode_t>(0755)) == 0;
    }
    std::string data;
    if (!read_file(running_path, data)) {
        return false;
    }
    const std::string tmp = cfg.self_path + ".tmp";
    if (!write_file(tmp, data, 0755)) {
        return false;
    }
    if (::chmod(tmp.c_str(), static_cast<mode_t>(0755)) != 0) {
        return false;
    }
    return std::rename(tmp.c_str(), cfg.self_path.c_str()) == 0;
}

bool install_init(const Config& cfg) {
    std::string script;
    script += "#!/bin/sh /etc/rc.common\n";
    script += '\n';
    script += "START=99\n";
    script += "STOP=10\n";
    script += "USE_PROCD=1\n";
    script += '\n';
    script += "start_service() {\n";
    script += "\tprocd_open_instance ytsteer\n";
    script += "\tprocd_set_param command " + cfg.self_path + " daemon\n";
    if (!cfg.steer) {
        script += "\tprocd_set_param env YTSTEER_STEER=0\n";
    }
    if (!cfg.quic_block) {
        script += "\tprocd_set_param env YTSTEER_QUIC_BLOCK=0\n";
    }
    script += "\tprocd_set_param respawn 3600 10 0\n";
    script += "\tprocd_set_param stdout 1\n";
    script += "\tprocd_set_param stderr 1\n";
    script += "\tprocd_close_instance\n";
    if (cfg.steer) {
        script += "\tprocd_open_instance dnsdelay\n";
        script += "\tprocd_set_param command /usr/bin/nfqws2 \\\n";
        script += "\t\t--qnum=301 --filter-udp=* --payload=dns_response \\\n";
        script += "\t\t--lua-init=@/etc/nfqws2/lua/zapret-lib.lua \\\n";
        script += "\t\t--lua-init=@/etc/nfqws2/lua/zapret-antidpi.lua \\\n";
        script += "\t\t--lua-init=@/etc/nfqws2/lua/zapret-auto.lua \\\n";
        script += "\t\t--lua-desync=condition:iff=cond_payload_str:pattern=googlevideo \\\n";
        script += "\t\t--lua-desync=send:delay=400 --lua-desync=drop \\\n";
        script += "\t\t--user=nobody --chdir=/tmp\n";
        script += "\tprocd_set_param respawn 3600 10 0\n";
        script += "\tprocd_close_instance\n";
    }
    script += "}\n";
    script += '\n';
    script += "stop_service() {\n";
    script += "\t" + cfg.self_path + " table-delete\n";
    script += "}\n";
    if (!write_file(cfg.init_path, script, 0755)) {
        return false;
    }
    return ::chmod(cfg.init_path.c_str(), static_cast<mode_t>(0755)) == 0;
}

void print_tail(const std::string& content, size_t max_lines) {
    if (content.empty()) {
        return;
    }
    size_t end = content.size();
    if (content.back() == '\n') {
        --end;
    }
    size_t count = 0;
    size_t start = 0;
    size_t pos = end;
    while (pos > 0) {
        --pos;
        if (content.at(pos) == '\n') {
            ++count;
            if (count == max_lines) {
                start = pos + 1;
                break;
            }
        }
    }
    std::cout.write(content.data() + start, static_cast<std::streamsize>(content.size() - start));
}

int cmd_status(const Config& cfg, const Nft& nft, const Frontend& frontend) {
    const std::string table_out = nft.list_table_combined();
    if (!table_out.empty()) {
        std::cout << table_out;
        if (table_out.back() != '\n') {
            std::cout << '\n';
        }
    }
    std::cout << "--- sets\n";
    const std::vector<std::string> sets = {"yt4", "ytui", "ytp0", "ytp1", "ytbad", "ytui_pin"};
    for (const auto& set_name : sets) {
        const auto ips = nft.set_ips(set_name);
        std::cout << set_name << ": " << ips.size() << '\n';
    }
    std::cout << "--- frontend\n";
    const std::string current = frontend.current();
    if (!current.empty()) {
        std::cout << current << '\n';
    }
    std::cout << "--- state\n";
    std::string state_content;
    if (read_file(cfg.state_path, state_content)) {
        std::cout.write(state_content.data(), static_cast<std::streamsize>(state_content.size()));
    }
    std::cout << "--- log\n";
    std::string log_content;
    if (read_file(cfg.log_path, log_content)) {
        print_tail(log_content, 20);
    }
    return 0;
}

int cmd_install(const Config& cfg,
                Logger& log,
                Engine& engine,
                const std::string& source_path,
                const std::string& host) {
    if (!install_self(cfg, source_path)) {
        std::cerr << "install failed: cannot install " << cfg.self_path << '\n';
        return 1;
    }
    if (!install_init(cfg)) {
        std::cerr << "install failed: cannot write " << cfg.init_path << '\n';
        return 1;
    }
    engine.ensure_table();
    dnsmasq_on(cfg, log);
    seed(cfg, host);
    run_command({cfg.init_path, "enable"});
    run_command({cfg.init_path, "restart"});
    remove_file("/root/ytsteer.sh");
    log.write("install host=" + (host.empty() ? std::string("none") : host));
    std::cout << "installed\n";
    return 0;
}

int cmd_remove(const Config& cfg, Logger& log, const Nft& nft) {
    run_command({cfg.init_path, "stop"});
    run_command({cfg.init_path, "disable"});
    nft.delete_table();
    dnsmasq_off(cfg, log);
    log.write("removed (service disabled, table deleted, dnsmasq line removed)");
    std::cout << "removed\n";
    return 0;
}

int cmd_uninstall(const Config& cfg, Logger& log, const Nft& nft) {
    cmd_remove(cfg, log, nft);
    remove_file(cfg.self_path);
    remove_file(cfg.init_path);
    remove_file("/root/ytsteer.sh");
    remove_file(cfg.state_path);
    remove_file(cfg.ipmap_path);
    remove_file(cfg.frontend_state_path);
    remove_file(cfg.frontend_fails_path);
    remove_file(cfg.frontend_legacy_conf_path);
    log.write("uninstalled");
    std::cout << "uninstalled\n";
    return 0;
}

}  // namespace

int run_cli(int argc, char* const* argv) {
    const std::string command = argc >= 2 ? argv[1] : "";
    if (command == "--version" || command == "-V") {
#ifdef YTSTEER_VERSION
        std::cout << "ytsteer " << YTSTEER_VERSION << '\n';
#else
        std::cout << "ytsteer\n";
#endif
        return 0;
    }
    const Config cfg = Config::from_env();
    Logger log(cfg.log_path);
    CurlClient curl;
    Nft nft(cfg);
    Frontend frontend(cfg, log, nft, curl);
    Engine engine(cfg, log, nft, curl, frontend);
    if (command == "daemon") {
        engine.daemon();
        return 0;
    }
    if (command == "install") {
        const std::string host = argc >= 3 ? argv[2] : "";
        const std::string source_path = argc >= 1 && argv[0] != nullptr ? argv[0] : "";
        return cmd_install(cfg, log, engine, source_path, host);
    }
    if (command == "remove") {
        return cmd_remove(cfg, log, nft);
    }
    if (command == "uninstall") {
        return cmd_uninstall(cfg, log, nft);
    }
    if (command == "refresh") {
        engine.refresh(0);
        frontend.check();
        return 0;
    }
    if (command == "frontend") {
        engine.ensure_table();
        frontend.check();
        return 0;
    }
    if (command == "status") {
        return cmd_status(cfg, nft, frontend);
    }
    if (command == "table-delete") {
        nft.delete_table();
        return 0;
    }
    const std::string prog = argc >= 1 && argv[0] != nullptr ? argv[0] : "ytsteer";
    std::cerr << "usage: " << prog
              << " install [host]|remove|uninstall|status|refresh|frontend|table-delete|daemon\n";
    return 2;
}

}  // namespace ytsteer
