#ifndef YTSTEER_BIN
#define YTSTEER_BIN "ytsteer"
#endif

#include "core.hpp"
#include "frontend.hpp"
#include "net.hpp"
#include "state.hpp"

#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <system_error>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

std::string visible(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 16);
    for (const char ch : text) {
        if (ch == '\n') {
            out += "\\n";
        } else if (ch == '\r') {
            out += "\\r";
        } else if (ch == '\t') {
            out += "\\t";
        } else {
            out += ch;
        }
    }
    return out;
}

void check_true(bool ok, const char* expr, const char* file, int line) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::cerr << file << ':' << line << ": CHECK failed: " << expr << '\n';
    }
}

void check_eq(const std::string& got,
              const std::string& want,
              const char* got_expr,
              const char* want_expr,
              const char* file,
              int line) {
    ++g_checks;
    if (got != want) {
        ++g_failures;
        std::cerr << file << ':' << line << ": CHECK_EQ failed: " << got_expr << " == "
                  << want_expr << "\n  got:  " << visible(got) << "\n  want: " << visible(want)
                  << '\n';
    }
}

void check_int(long long got,
               long long want,
               const char* got_expr,
               const char* want_expr,
               const char* file,
               int line) {
    ++g_checks;
    if (got != want) {
        ++g_failures;
        std::cerr << file << ':' << line << ": CHECK_INT failed: " << got_expr << " == "
                  << want_expr << " (got " << got << ", want " << want << ")\n";
    }
}

void check_contains(const std::string& haystack,
                    const std::string& needle,
                    const char* haystack_expr,
                    const char* needle_expr,
                    const char* file,
                    int line) {
    ++g_checks;
    if (haystack.find(needle) == std::string::npos) {
        ++g_failures;
        std::cerr << file << ':' << line << ": CHECK_CONTAINS failed: " << haystack_expr
                  << " contains " << needle_expr << "\n  needle: " << visible(needle)
                  << "\n  haystack: " << visible(haystack) << '\n';
    }
}

#define CHECK(expr) check_true((expr), #expr, __FILE__, __LINE__)
#define CHECK_EQ(got, want) check_eq((got), (want), #got, #want, __FILE__, __LINE__)
#define CHECK_INT(got, want)                                                                  \
    check_int(static_cast<long long>(got), static_cast<long long>(want), #got, #want, __FILE__, \
              __LINE__)
#define CHECK_CONTAINS(haystack, needle) \
    check_contains((haystack), (needle), #haystack, #needle, __FILE__, __LINE__)

std::string read_or_empty(const std::string& path) {
    std::string data;
    (void)ytsteer::read_file(path, data);
    return data;
}

bool write_text(const std::string& path, const std::string& data, unsigned int mode = 0644) {
    return ytsteer::write_file(path, data, mode);
}

bool has_line(const std::string& content, const std::string& target) {
    std::size_t pos = 0;
    while (pos < content.size()) {
        const std::size_t nl = content.find('\n', pos);
        const std::size_t end = nl == std::string::npos ? content.size() : nl;
        if (content.compare(pos, end - pos, target) == 0) {
            return true;
        }
        if (nl == std::string::npos) {
            break;
        }
        pos = nl + 1;
    }
    return false;
}

long long count_substr(const std::string& content, const std::string& needle) {
    if (needle.empty()) {
        return 0;
    }
    long long count = 0;
    std::size_t pos = 0;
    while ((pos = content.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

long long count_line_equal(const std::string& content, const std::string& target) {
    long long count = 0;
    std::size_t pos = 0;
    while (pos < content.size()) {
        const std::size_t nl = content.find('\n', pos);
        const std::size_t end = nl == std::string::npos ? content.size() : nl;
        if (end - pos == target.size() && content.compare(pos, target.size(), target) == 0) {
            ++count;
        }
        if (nl == std::string::npos) {
            break;
        }
        pos = nl + 1;
    }
    return count;
}

class TempRoot {
public:
    TempRoot() {
        char tmpl[] = "/tmp/ytsteer_it_XXXXXX";
        char* made = ::mkdtemp(tmpl);
        if (made == nullptr) {
            throw std::runtime_error("mkdtemp failed");
        }
        path_ = made;
    }

    ~TempRoot() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    TempRoot(const TempRoot&) = delete;
    TempRoot& operator=(const TempRoot&) = delete;

    const std::string& path() const { return path_; }

private:
    std::string path_;
};

struct Fixture {
    TempRoot root;
    std::string base;

    Fixture()
        : base(root.path()) {
        static const char* const dirs[] = {
            "bin", "usr/bin", "etc/init.d", "var/log", "root", "tmp"};
        for (const char* dir : dirs) {
            std::filesystem::create_directories(p(dir));
        }
        write_fakes();
    }

    std::string p(const std::string& rel) const { return base + "/" + rel; }

    void write_script(const std::string& rel, const std::string& body) const {
        const std::string path = p(rel);
        (void)ytsteer::write_file(path, body, static_cast<unsigned int>(0755));
        (void)::chmod(path.c_str(), static_cast<mode_t>(0755));
    }

    void write_fakes() const {
        std::string nft = "#!/bin/sh\n";
        nft += "root='" + base + "'\n";
        nft += "printf '%s\\n' \"$*\" >> \"$root/nft.log\"\n";
        nft += "case \"$1\" in\n";
        nft += "  list)\n";
        nft += "    case \"$2\" in\n";
        nft += "      table)\n";
        nft += "        if [ -f \"$root/nft_table.out\" ]; then cat \"$root/nft_table.out\"; fi\n";
        nft += "        if [ -f \"$root/nft_table.rc\" ]; then exit \"$(cat "
               "\"$root/nft_table.rc\")\"; fi\n";
        nft += "        exit 0\n";
        nft += "        ;;\n";
        nft += "      chain)\n";
        nft += "        name=\"$5\"\n";
        nft += "        if [ -f \"$root/nft_chain_${name}.out\" ]; then cat "
               "\"$root/nft_chain_${name}.out\"; fi\n";
        nft += "        if [ -f \"$root/nft_chain_${name}.rc\" ]; then exit "
               "\"$(cat \"$root/nft_chain_${name}.rc\")\"; fi\n";
        nft += "        exit 0\n";
        nft += "        ;;\n";
        nft += "      set)\n";
        nft += "        name=\"$5\"\n";
        nft += "        if [ -f \"$root/nft_set_${name}.out\" ]; then cat "
               "\"$root/nft_set_${name}.out\"; fi\n";
        nft += "        if [ -f \"$root/nft_set_${name}.rc\" ]; then exit "
               "\"$(cat \"$root/nft_set_${name}.rc\")\"; fi\n";
        nft += "        exit 0\n";
        nft += "        ;;\n";
        nft += "    esac\n";
        nft += "    ;;\n";
        nft += "  -f)\n";
        nft += "    if [ \"$2\" = \"-\" ]; then cat > \"$root/nft_batch.log\"; else cat > "
               "/dev/null; fi\n";
        nft += "    exit 0\n";
        nft += "    ;;\n";
        nft += "esac\n";
        nft += "exit 0\n";
        write_script("bin/nft", nft);

        std::string ip = "#!/bin/sh\n";
        ip += "printf '%s\\n' \"$*\" >> '" + base + "/ip.log'\n";
        ip += "printf '1.1.1.1 dev wan src 203.0.113.5 metric 100\\n'\n";
        write_script("bin/ip", ip);

        std::string nslookup = "#!/bin/sh\n";
        nslookup += "printf '%s\\n' \"$*\" >> '" + base + "/nslookup.log'\n";
        nslookup += "printf 'Server: 127.0.0.1\\nAddress: 127.0.0.1\\n\\nName: %s\\nAddress: "
                    "198.51.100.7\\n' \"${1:-host}\"\n";
        write_script("bin/nslookup", nslookup);

        std::string dnsmasq = "#!/bin/sh\n";
        dnsmasq += "printf '%s\\n' \"$*\" >> '" + base + "/dnsmasq.log'\n";
        dnsmasq += "if [ -f '" + base + "/dnsmasq_fail' ]; then exit 1; fi\n";
        dnsmasq += "exit 0\n";
        write_script("bin/dnsmasq", dnsmasq);

        std::string dnsmasq_fail = "#!/bin/sh\n";
        dnsmasq_fail += "printf '%s\\n' \"$*\" >> '" + base + "/dnsmasq_bad.log'\n";
        dnsmasq_fail += "exit 1\n";
        write_script("bin/dnsmasq-fail", dnsmasq_fail);

        std::string dnsmasq_init = "#!/bin/sh\n";
        dnsmasq_init += "printf '%s\\n' \"$*\" >> '" + base + "/dnsmasq_init.log'\n";
        dnsmasq_init += "exit 0\n";
        write_script("bin/dnsmasq-init", dnsmasq_init);
    }

    std::map<std::string, std::string> base_env() const {
        return {
            {"YTSTEER_SELF", p("usr/bin/ytsteer")},
            {"YTSTEER_INIT", p("etc/init.d/ytsteer")},
            {"YTSTEER_LOG", p("var/log/ytsteer.log")},
            {"YTSTEER_STATE", p("root/ytsteer.state")},
            {"YTSTEER_IPMAP", p("root/ytsteer.ipmap")},
            {"YTSTEER_BAD", p("root/ytsteer.bad")},
            {"YTSTEER_FRONTEND_STATE", p("root/ytsteer.frontend")},
            {"YTSTEER_FRONTEND_FAILS", p("tmp/ytsteer.frontend.fails")},
            {"YTSTEER_FRONTEND_LEGACY_CONF", p("etc/ytsteer-frontend.conf")},
            {"YTSTEER_DNSMASQ_CONF", p("etc/dnsmasq.conf")},
            {"YTSTEER_DNSMASQ_INIT", p("bin/dnsmasq-init")},
            {"YTSTEER_TMP_DIR", p("tmp")},
            {"YTSTEER_PENDING", p("tmp/ytsteer.pending")},
            {"YTSTEER_NFT_BIN", p("bin/nft")},
            {"YTSTEER_IP_BIN", p("bin/ip")},
            {"YTSTEER_NSLOOKUP_BIN", p("bin/nslookup")},
            {"YTSTEER_DNSMASQ_BIN", p("bin/dnsmasq")},
        };
    }

    ytsteer::Config make_config() const {
        ytsteer::Config cfg;
        cfg.table = "ytsteer";
        cfg.self_path = p("usr/bin/ytsteer");
        cfg.init_path = p("etc/init.d/ytsteer");
        cfg.log_path = p("var/log/ytsteer.log");
        cfg.state_path = p("root/ytsteer.state");
        cfg.ipmap_path = p("root/ytsteer.ipmap");
        cfg.bad_path = p("root/ytsteer.bad");
        cfg.frontend_state_path = p("root/ytsteer.frontend");
        cfg.frontend_fails_path = p("tmp/ytsteer.frontend.fails");
        cfg.frontend_legacy_conf_path = p("etc/ytsteer-frontend.conf");
        cfg.dnsmasq_conf_path = p("etc/dnsmasq.conf");
        cfg.dnsmasq_init_path = p("bin/dnsmasq-init");
        cfg.tmp_dir = p("tmp");
        cfg.pending_path = p("tmp/ytsteer.pending");
        cfg.nft_bin = p("bin/nft");
        cfg.ip_bin = p("bin/ip");
        cfg.nslookup_bin = p("bin/nslookup");
        cfg.dnsmasq_bin = p("bin/dnsmasq");
        return cfg;
    }
};

struct RunResult {
    int exit_code = -1;
    bool timed_out = false;
    std::string out;
    std::string err;
};

const std::vector<std::string>& sensitive_env() {
    static const std::vector<std::string> sensitive = {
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
        "LAN",
        "LANIF",
        "WANIF",
        "SNI",
        "BLOCKS",
        "PROBE_TIMEOUT",
        "CLASSIFY_TIMEOUT",
        "FRONTEND_STATE",
        "http_proxy",
        "https_proxy",
        "all_proxy",
        "HTTP_PROXY",
        "HTTPS_PROXY",
        "ALL_PROXY",
        "no_proxy",
        "NO_PROXY",
    };
    return sensitive;
}

void redirect_child_io(const std::string& out_path, const std::string& err_path) {
    const int in_fd = ::open("/dev/null", O_RDONLY);
    if (in_fd >= 0) {
        (void)::dup2(in_fd, STDIN_FILENO);
        ::close(in_fd);
    }
    const int out_fd =
        ::open(out_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, static_cast<mode_t>(0644));
    if (out_fd >= 0) {
        (void)::dup2(out_fd, STDOUT_FILENO);
        ::close(out_fd);
    }
    const int err_fd =
        ::open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, static_cast<mode_t>(0644));
    if (err_fd >= 0) {
        (void)::dup2(err_fd, STDERR_FILENO);
        ::close(err_fd);
    }
}

void apply_child_env(const std::map<std::string, std::string>& env) {
    for (const std::string& key : sensitive_env()) {
        (void)::unsetenv(key.c_str());
    }
    for (const auto& entry : env) {
        (void)::setenv(entry.first.c_str(), entry.second.c_str(), 1);
    }
}

RunResult run_bin(const Fixture& fx,
                  const std::vector<std::string>& args,
                  const std::map<std::string, std::string>& env,
                  int timeout_secs = 20,
                  const std::string& argv0 = YTSTEER_BIN,
                  const std::string& cwd = std::string()) {
    RunResult result;
    const std::string out_path = fx.p(".run.out");
    const std::string err_path = fx.p(".run.err");

    std::vector<std::string> argv_store;
    argv_store.reserve(args.size() + 1);
    argv_store.push_back(argv0);
    for (const std::string& arg : args) {
        argv_store.push_back(arg);
    }
    std::vector<char*> argv;
    argv.reserve(argv_store.size() + 1);
    for (std::string& arg : argv_store) {
        argv.push_back(arg.data());
    }
    argv.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) {
        return result;
    }
    if (pid == 0) {
        redirect_child_io(out_path, err_path);
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) {
            ::_exit(126);
        }
        apply_child_env(env);
        ::execvp(argv_store[0].c_str(), argv.data());
        ::_exit(127);
    }

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(timeout_secs);
    int status = 0;
    for (;;) {
        const pid_t waited = ::waitpid(pid, &status, WNOHANG);
        if (waited == pid) {
            if (WIFEXITED(status)) {
                result.exit_code = WEXITSTATUS(status);
            } else if (WIFSIGNALED(status)) {
                result.exit_code = 128 + WTERMSIG(status);
            }
            break;
        }
        if (waited < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            result.timed_out = true;
            (void)::kill(pid, SIGKILL);
            int ignored_status = 0;
            while (::waitpid(pid, &ignored_status, 0) < 0 && errno == EINTR) {
            }
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    result.out = read_or_empty(out_path);
    result.err = read_or_empty(err_path);
    return result;
}

void test_cli(Fixture& fx) {
    const std::map<std::string, std::string> env = fx.base_env();

    const RunResult no_args = run_bin(fx, {}, env);
    CHECK(!no_args.timed_out);
    CHECK_INT(no_args.exit_code, 2);
    CHECK_EQ(no_args.out, std::string());
    CHECK_CONTAINS(no_args.err, "usage:");
    for (const char* cmd :
         {"install", "remove", "uninstall", "status", "refresh", "frontend", "table-delete",
          "daemon"}) {
        CHECK_CONTAINS(no_args.err, cmd);
    }

    const RunResult unknown = run_bin(fx, {"bogus-command"}, env);
    CHECK(!unknown.timed_out);
    CHECK_INT(unknown.exit_code, 2);
    CHECK_EQ(unknown.out, std::string());
    CHECK_CONTAINS(unknown.err, "usage:");

    const RunResult version = run_bin(fx, {"--version"}, env);
    CHECK(!version.timed_out);
    CHECK_INT(version.exit_code, 0);
    CHECK(!version.out.empty());
}

void test_install_remove_uninstall(Fixture& fx) {
    const std::map<std::string, std::string> env = fx.base_env();
    const std::string dnsmasq_conf = fx.p("etc/dnsmasq.conf");
    const std::string backup = dnsmasq_conf + ".ytsteer.bak";
    const std::string legacy_conf = fx.p("etc/ytsteer-frontend.conf");
    const std::string original =
        "# unrelated setting\n"
        "server=127.0.0.1\n"
        "address=/youtube.com/192.0.2.10\n"
        "conf-file=/etc/ytsteer-frontend.conf\n"
        "log-queries\n";
    CHECK(write_text(dnsmasq_conf, original));
    CHECK(write_text(legacy_conf, "address=/youtube.com/192.0.2.10\n"));

    const std::string l1 = "nftset=/googlevideo.com/4#inet#ytsteer#yt4";
    const std::string l2 =
        "nftset=/youtube.com/youtubei.googleapis.com/ytimg.com/ggpht.com/youtu.be/4#inet#ytsteer"
        "#ytui";

    const RunResult installed = run_bin(fx, {"install", "example.com"}, env);
    CHECK(!installed.timed_out);
    CHECK_INT(installed.exit_code, 0);
    CHECK_EQ(installed.out, std::string("installed\n"));
    CHECK_EQ(installed.err, std::string());

    const std::string self = env.at("YTSTEER_SELF");
    const std::string init = env.at("YTSTEER_INIT");
    CHECK(ytsteer::file_exists(self));
    struct stat self_stat{};
    CHECK(::stat(self.c_str(), &self_stat) == 0);
    CHECK(static_cast<int>(self_stat.st_mode & 0777) == 0755);
    const std::string self_data = read_or_empty(self);
    const std::string source_data = read_or_empty(YTSTEER_BIN);
    CHECK(!source_data.empty());
    CHECK(self_data == source_data);

    CHECK(ytsteer::file_exists(init));
    struct stat init_stat{};
    CHECK(::stat(init.c_str(), &init_stat) == 0);
    CHECK(static_cast<int>(init_stat.st_mode & 0777) == 0755);
    const std::string init_body = read_or_empty(init);
    CHECK_CONTAINS(init_body, "procd_open_instance ytsteer");
    CHECK_CONTAINS(init_body, "procd_open_instance dnsdelay");
    CHECK_CONTAINS(init_body, "procd_set_param command " + self + " daemon");
    CHECK_CONTAINS(init_body, "--qnum=301");
    CHECK_CONTAINS(init_body, "stop_service() {");
    CHECK_CONTAINS(init_body, self + " table-delete");

    CHECK_EQ(read_or_empty(backup), original);

    const std::string after_install = read_or_empty(dnsmasq_conf);
    CHECK_EQ(after_install, original + l1 + "\n" + l2 + "\n");
    CHECK(has_line(after_install, l1));
    CHECK(has_line(after_install, l2));
    CHECK(has_line(after_install, "address=/youtube.com/192.0.2.10"));
    CHECK(has_line(after_install, "conf-file=/etc/ytsteer-frontend.conf"));

    CHECK(has_line(read_or_empty(fx.p("nslookup.log")), "example.com 127.0.0.1"));
    const std::string install_log = read_or_empty(env.at("YTSTEER_LOG"));
    CHECK_CONTAINS(install_log, "dnsmasq nftset enabled");
    CHECK_CONTAINS(install_log, "install host=example.com");
    CHECK(has_line(read_or_empty(fx.p("dnsmasq_init.log")), "restart"));
    CHECK(has_line(read_or_empty(fx.p("nft.log")), "add table inet ytsteer"));

    const RunResult removed = run_bin(fx, {"remove"}, env);
    CHECK(!removed.timed_out);
    CHECK_INT(removed.exit_code, 0);
    CHECK_EQ(removed.out, std::string("removed\n"));
    const std::string after_remove = read_or_empty(dnsmasq_conf);
    CHECK_EQ(after_remove, "# unrelated setting\nserver=127.0.0.1\nlog-queries\n");
    CHECK(!ytsteer::file_exists(legacy_conf));
    CHECK(has_line(read_or_empty(fx.p("nft.log")), "delete table inet ytsteer"));
    CHECK(count_line_equal(read_or_empty(fx.p("dnsmasq_init.log")), "restart") >= 2);
    const std::string remove_log = read_or_empty(env.at("YTSTEER_LOG"));
    CHECK_CONTAINS(remove_log, "dnsmasq nftset disabled");
    CHECK_CONTAINS(remove_log, "removed (service disabled, table deleted, dnsmasq line removed)");

    const RunResult reinstalled = run_bin(fx, {"install", "example.com"}, env);
    CHECK(!reinstalled.timed_out);
    CHECK_INT(reinstalled.exit_code, 0);
    CHECK(ytsteer::file_exists(self));
    CHECK(ytsteer::file_exists(init));
    CHECK(write_text(env.at("YTSTEER_STATE"), "wan 203.0.113.5\nts 1\n51200 0 ok\n"));
    CHECK(write_text(env.at("YTSTEER_IPMAP"), "198.51.100.7 0 1\n"));
    CHECK(write_text(env.at("YTSTEER_FRONTEND_STATE"), "203.0.113.9\n"));
    CHECK(write_text(env.at("YTSTEER_FRONTEND_FAILS"), "0\n"));
    CHECK(write_text(legacy_conf, "address=/youtube.com/192.0.2.10\n"));

    const RunResult uninstalled = run_bin(fx, {"uninstall"}, env);
    CHECK(!uninstalled.timed_out);
    CHECK_INT(uninstalled.exit_code, 0);
    CHECK_CONTAINS(uninstalled.out, "uninstalled\n");
    CHECK(!ytsteer::file_exists(self));
    CHECK(!ytsteer::file_exists(init));
    CHECK(!ytsteer::file_exists(env.at("YTSTEER_STATE")));
    CHECK(!ytsteer::file_exists(env.at("YTSTEER_IPMAP")));
    CHECK(!ytsteer::file_exists(env.at("YTSTEER_FRONTEND_STATE")));
    CHECK(!ytsteer::file_exists(env.at("YTSTEER_FRONTEND_FAILS")));
    CHECK(!ytsteer::file_exists(legacy_conf));
    CHECK(ytsteer::file_exists(YTSTEER_BIN));
    const std::string after_uninstall = read_or_empty(dnsmasq_conf);
    CHECK(after_uninstall.find("nftset=") == std::string::npos);
    CHECK_CONTAINS(read_or_empty(env.at("YTSTEER_LOG")), "uninstalled");
}

void test_status(Fixture& fx) {
    const std::map<std::string, std::string> env = fx.base_env();
    const std::string table_out = "table inet ytsteer {\n\tchain pre {\n\t}\n}\n";
    CHECK(write_text(fx.p("nft_table.out"), table_out));
    CHECK(write_text(fx.p("nft_set_yt4.out"),
                     "set yt4 {\n\telements = { 198.51.100.1, 198.51.100.2 }\n}\n"));
    CHECK(write_text(fx.p("nft_set_ytui.out"), "set ytui {\n\telements = { 198.51.100.3 }\n}\n"));
    CHECK(write_text(fx.p("nft_set_ytp0.out"), "elements = { 198.51.100.4 }\n"));
    CHECK(write_text(fx.p("nft_set_ytp1.out"),
                     "elements = { 198.51.100.5, 198.51.100.6, 198.51.100.7 }\n"));
    CHECK(write_text(fx.p("nft_set_ytbad.out"), "set ytbad {\n}\n"));
    CHECK(write_text(fx.p("nft_set_ytui_pin.out"), "elements = { 198.51.100.8 }\n"));
    const std::string state_content = "wan 203.0.113.5\nts 1700000000\n51200 0 ok\n";
    CHECK(write_text(env.at("YTSTEER_STATE"), state_content));
    CHECK(write_text(env.at("YTSTEER_FRONTEND_STATE"), "203.0.113.9\n"));
    std::string log_content;
    for (int i = 1; i <= 25; ++i) {
        char buf[32];
        (void)std::snprintf(buf, sizeof(buf), "log line %02d\n", i);
        log_content += buf;
    }
    CHECK(write_text(env.at("YTSTEER_LOG"), log_content));

    std::string expected = table_out;
    expected += "--- sets\n";
    expected += "yt4: 2\n";
    expected += "ytui: 1\n";
    expected += "ytp0: 1\n";
    expected += "ytp1: 3\n";
    expected += "ytbad: 0\n";
    expected += "ytui_pin: 1\n";
    expected += "--- frontend\n";
    expected += "203.0.113.9\n";
    expected += "--- state\n";
    expected += state_content;
    expected += "--- log\n";
    for (int i = 6; i <= 25; ++i) {
        char buf[32];
        (void)std::snprintf(buf, sizeof(buf), "log line %02d\n", i);
        expected += buf;
    }

    const RunResult result = run_bin(fx, {"status"}, env);
    CHECK(!result.timed_out);
    CHECK_INT(result.exit_code, 0);
    CHECK_EQ(result.out, expected);
    CHECK_EQ(result.err, std::string());
}

void test_refresh_no_apply(Fixture& fx) {
    const std::map<std::string, std::string> env = fx.base_env();
    const std::string state_file = env.at("YTSTEER_STATE");
    const std::string initial_state =
        "wan 203.0.113.5\nts 1700000000\n51200 0 ok\n51264 1 ok\n";
    CHECK(write_text(state_file, initial_state));
    CHECK(write_text(fx.p("nft_table.out"), "table inet ytsteer {\n}\n"));
    CHECK(write_text(fx.p("nft_chain_pre.out"), "ct mark set numgen inc mod 16 offset 1\n"));

    const RunResult result = run_bin(fx, {"refresh"}, env, 30);
    CHECK(!result.timed_out);
    CHECK_INT(result.exit_code, 0);
    const std::string log_body = read_or_empty(env.at("YTSTEER_LOG"));
    CHECK_CONTAINS(log_body, "refresh ok=2 down=0 changed=0");
    CHECK_CONTAINS(log_body, "frontend no state");
    CHECK(!ytsteer::file_exists(fx.p("nft_batch.log")));
    CHECK(!has_line(read_or_empty(fx.p("nft.log")), "-f -"));
    CHECK_EQ(read_or_empty(state_file), initial_state);
    CHECK(!ytsteer::file_exists(env.at("YTSTEER_IPMAP")));
}

void test_refresh_apply(Fixture& fx) {
    std::map<std::string, std::string> env = fx.base_env();
    env["YTSTEER_TABLE"] = "ytsteer_test";
    const std::string state_file = env.at("YTSTEER_STATE");
    CHECK(write_text(state_file,
                     "wan 203.0.113.5\nts 1700000000\n51200 0 ok\n51264 1 ok\n"));
    CHECK(write_text(fx.p("nft_table.out"), "table inet ytsteer_test {\n}\n"));
    CHECK(write_text(fx.p("nft_chain_pre.out"),
                     "ip saddr 192.168.1.0/24 tcp dport 443 counter\n"));
    CHECK(write_text(env.at("YTSTEER_FRONTEND_STATE"), "127.0.0.1\n"));

    const RunResult result = run_bin(fx, {"refresh"}, env, 30);
    CHECK(!result.timed_out);
    CHECK_INT(result.exit_code, 0);
    const std::string batch = read_or_empty(fx.p("nft_batch.log"));
    CHECK(!batch.empty());
    CHECK(has_line(batch, "flush chain inet ytsteer_test pre"));
    CHECK(has_line(batch, "flush chain inet ytsteer_test post"));
    CHECK(has_line(batch, "flush chain inet ytsteer_test dnsdelay"));
    CHECK(has_line(batch,
                   "add rule inet ytsteer_test dnsdelay oifname \"br-lan\" ip saddr "
                   "192.168.1.0/24 ip daddr 192.168.1.0/24 udp sport 53 queue num 301 bypass"));
    CHECK(has_line(batch,
                   "add rule inet ytsteer_test pre iifname \"br-lan\" ip saddr 192.168.1.0/24 "
                   "ip daddr @ytp0 tcp dport 443 ct state new counter ct mark set numgen inc "
                   "mod 16 offset 1 return"));
    CHECK(has_line(batch,
                   "add rule inet ytsteer_test pre iifname \"br-lan\" ip saddr 192.168.1.0/24 "
                   "ip daddr @ytp1 tcp dport 443 ct state new counter ct mark set numgen inc "
                   "mod 16 offset 1 return"));
    CHECK(has_line(batch,
                   "add rule inet ytsteer_test pre iifname \"br-lan\" ip saddr 192.168.1.0/24 "
                   "ip daddr @ytui_pin udp dport 443 counter reject with icmp "
                   "port-unreachable"));
    CHECK_CONTAINS(batch, "numgen");
    CHECK_INT(count_substr(batch, " post oifname \"wan\" "), 32);
    CHECK(has_line(batch,
                   "add rule inet ytsteer_test post oifname \"wan\" ip saddr 192.168.1.0/24 "
                   "ip daddr @ytp0 tcp dport 443 ct mark 1 counter snat ip to "
                   "203.0.113.5:51200-51203"));
    CHECK(has_line(batch,
                   "add rule inet ytsteer_test post oifname \"wan\" ip saddr 192.168.1.0/24 "
                   "ip daddr @ytp1 tcp dport 443 ct mark 1 counter snat ip to "
                   "203.0.113.5:51204-51207"));
    CHECK(has_line(batch,
                   "add rule inet ytsteer_test post oifname \"wan\" ip saddr 192.168.1.0/24 "
                   "ip daddr @ytp0 tcp dport 443 ct mark 9 counter snat ip to "
                   "203.0.113.5:51268-51271"));
    CHECK(has_line(batch,
                   "add rule inet ytsteer_test post oifname \"wan\" ip saddr 192.168.1.0/24 "
                   "ip daddr @ytp1 tcp dport 443 ct mark 9 counter snat ip to "
                   "203.0.113.5:51264-51267"));
    CHECK(batch.find("inet ytsteer ") == std::string::npos);
    const std::string nft_log = read_or_empty(fx.p("nft.log"));
    CHECK(has_line(nft_log, "-f -"));
    CHECK(has_line(nft_log, "list table inet ytsteer_test"));
    CHECK(has_line(nft_log, "list chain inet ytsteer_test pre"));
    const std::string log_body = read_or_empty(env.at("YTSTEER_LOG"));
    CHECK_CONTAINS(log_body, "applied blocks=2 wan=203.0.113.5");
    CHECK_CONTAINS(log_body, "refresh ok=2 down=0 changed=0");
}

void test_frontend_direct(Fixture& fx) {
    ytsteer::Config cfg = fx.make_config();
    const std::string conf = cfg.dnsmasq_conf_path;
    const std::string original =
        "# base\n"
        "server=127.0.0.1\n"
        "address=/youtube.com/192.0.2.10\n"
        "conf-file=/etc/ytsteer-frontend.conf\n";
    CHECK(write_text(conf, original));

    ytsteer::Logger log(cfg.log_path);
    ytsteer::Nft nft(cfg);
    ytsteer::CurlClient curl;
    ytsteer::Frontend frontend(cfg, log, nft, curl);

    const std::string ip = "203.0.113.9";
    const std::string temp_path = cfg.tmp_dir + "/dnsmasq.conf.ytsteer."
                                  + std::to_string(static_cast<long long>(::getpid()));
    std::string marked_block = "# ytsteer-frontend begin\n";
    marked_block += "address=/youtube.com/" + ip + "\n";
    marked_block += "address=/youtubei.googleapis.com/" + ip + "\n";
    marked_block += "address=/youtube.googleapis.com/" + ip + "\n";
    marked_block += "address=/youtubeembeddedplayer.googleapis.com/" + ip + "\n";
    marked_block += "address=/jnn-pa.googleapis.com/" + ip + "\n";
    marked_block += "# ytsteer-frontend end\n";
    const std::string expected_conf = "# base\nserver=127.0.0.1\n" + marked_block;

    bool changed = false;
    CHECK(frontend.write_conf(ip, changed));
    CHECK(changed);
    CHECK_EQ(read_or_empty(conf), expected_conf);
    CHECK(!ytsteer::file_exists(temp_path));
    const std::string dnsmasq_log = read_or_empty(fx.p("dnsmasq.log"));
    CHECK_EQ(dnsmasq_log, "--test -C " + temp_path + "\n");
    CHECK_EQ(read_or_empty(fx.p("dnsmasq_init.log")), std::string());

    bool changed_again = true;
    CHECK(frontend.write_conf(ip, changed_again));
    CHECK(!changed_again);
    CHECK_EQ(read_or_empty(conf), expected_conf);
    CHECK_EQ(read_or_empty(fx.p("dnsmasq.log")), dnsmasq_log);
    CHECK_EQ(read_or_empty(fx.p("dnsmasq_init.log")), std::string());
    CHECK(!ytsteer::file_exists(temp_path));

    const std::string reset_conf = "# reset\nserver=127.0.0.1\n";
    CHECK(write_text(conf, reset_conf));
    CHECK(frontend.install(ip));
    CHECK_EQ(read_or_empty(conf), reset_conf + marked_block);
    CHECK_EQ(read_or_empty(cfg.frontend_state_path), ip + "\n");
    CHECK(!ytsteer::file_exists(temp_path));
    CHECK_INT(count_line_equal(read_or_empty(fx.p("dnsmasq.log")), "--test -C " + temp_path),
              2);
    const std::string nft_log = read_or_empty(fx.p("nft.log"));
    CHECK(has_line(nft_log, "flush set inet ytsteer ytui_pin"));
    CHECK(has_line(nft_log, "add element inet ytsteer ytui_pin { " + ip + " }"));
    CHECK_INT(count_line_equal(read_or_empty(fx.p("dnsmasq_init.log")), "restart"), 1);
    CHECK_CONTAINS(read_or_empty(cfg.log_path), "frontend dnsmasq restarted ip=" + ip);

    CHECK(frontend.install(ip));
    CHECK_INT(count_line_equal(read_or_empty(fx.p("dnsmasq.log")), "--test -C " + temp_path),
              2);
    CHECK_INT(count_line_equal(read_or_empty(fx.p("dnsmasq_init.log")), "restart"), 1);
    CHECK_INT(count_substr(read_or_empty(cfg.log_path), "frontend dnsmasq restarted ip=" + ip),
              1);

    ytsteer::Config bad_cfg = cfg;
    bad_cfg.dnsmasq_bin = fx.p("bin/dnsmasq-fail");
    bad_cfg.log_path = fx.p("var/log/ytsteer-bad.log");
    const std::string bad_original = "# before bad\nserver=127.0.0.1\n";
    CHECK(write_text(conf, bad_original));
    ytsteer::Logger bad_log(bad_cfg.log_path);
    ytsteer::Nft bad_nft(bad_cfg);
    ytsteer::CurlClient bad_curl;
    ytsteer::Frontend bad_frontend(bad_cfg, bad_log, bad_nft, bad_curl);

    bool bad_changed = false;
    CHECK(!bad_frontend.write_conf("203.0.113.55", bad_changed));
    CHECK_EQ(read_or_empty(conf), bad_original);
    CHECK(!ytsteer::file_exists(temp_path));
    CHECK_CONTAINS(read_or_empty(bad_cfg.log_path),
                   "frontend bad dnsmasq config ip=203.0.113.55");
    CHECK_EQ(read_or_empty(fx.p("dnsmasq_bad.log")), "--test -C " + temp_path + "\n");

    CHECK(!bad_frontend.install("203.0.113.56"));
    CHECK_EQ(read_or_empty(cfg.frontend_state_path), ip + "\n");
    CHECK_INT(count_line_equal(read_or_empty(fx.p("dnsmasq_init.log")), "restart"), 1);
    CHECK_CONTAINS(read_or_empty(bad_cfg.log_path),
                   "frontend bad dnsmasq config ip=203.0.113.56");
    CHECK(read_or_empty(bad_cfg.log_path).find("frontend dnsmasq restarted")
          == std::string::npos);

    bool leftover = false;
    for (const auto& entry : std::filesystem::directory_iterator(cfg.tmp_dir)) {
        if (entry.path().filename().string().rfind("dnsmasq.conf.ytsteer.", 0) == 0) {
            leftover = true;
        }
    }
    CHECK(!leftover);
}

void test_install_self_failure(Fixture& fx) {
    std::map<std::string, std::string> env = fx.base_env();
    const std::string missing_self = fx.p("missing-sub/usr/bin/ytsteer");
    env["YTSTEER_SELF"] = missing_self;

    const RunResult result = run_bin(fx, {"install"}, env);
    CHECK(!result.timed_out);
    CHECK_INT(result.exit_code, 1);
    CHECK_EQ(result.out, std::string());
    CHECK_CONTAINS(result.err, "install failed: cannot install");
    CHECK_CONTAINS(result.err, missing_self);
    CHECK(!ytsteer::file_exists(missing_self));
    CHECK(!ytsteer::file_exists(env.at("YTSTEER_INIT")));
    CHECK(!ytsteer::file_exists(env.at("YTSTEER_DNSMASQ_CONF")));
    CHECK_EQ(read_or_empty(fx.p("nft.log")), std::string());
    CHECK_EQ(read_or_empty(fx.p("dnsmasq_init.log")), std::string());
    CHECK_EQ(read_or_empty(env.at("YTSTEER_LOG")), std::string());
}

void test_install_init_failure(Fixture& fx) {
    std::map<std::string, std::string> env = fx.base_env();
    const std::string self = env.at("YTSTEER_SELF");
    const std::string missing_init = fx.p("missing-init/etc/init.d/ytsteer");
    env["YTSTEER_INIT"] = missing_init;

    const RunResult result = run_bin(fx, {"install"}, env);
    CHECK(!result.timed_out);
    CHECK_INT(result.exit_code, 1);
    CHECK_EQ(result.out, std::string());
    CHECK_CONTAINS(result.err, "install failed: cannot write");
    CHECK_CONTAINS(result.err, missing_init);
    CHECK(ytsteer::file_exists(self));
    CHECK(!ytsteer::file_exists(missing_init));
    CHECK(!ytsteer::file_exists(env.at("YTSTEER_DNSMASQ_CONF")));
    CHECK_EQ(read_or_empty(fx.p("nft.log")), std::string());
    CHECK_EQ(read_or_empty(fx.p("dnsmasq_init.log")), std::string());
    CHECK_EQ(read_or_empty(env.at("YTSTEER_LOG")), std::string());
}

void check_install_missing_dnsmasq_conf(Fixture& fx, const std::string& table) {
    std::map<std::string, std::string> env = fx.base_env();
    if (!table.empty()) {
        env["YTSTEER_TABLE"] = table;
    }
    const std::string active_table = table.empty() ? std::string("ytsteer") : table;
    const std::string conf = env.at("YTSTEER_DNSMASQ_CONF");
    const std::string backup = conf + ".ytsteer.bak";
    const std::string l1 = "nftset=/googlevideo.com/4#inet#" + active_table + "#yt4";
    const std::string l2 =
        "nftset=/youtube.com/youtubei.googleapis.com/ytimg.com/ggpht.com/youtu.be/4#inet#"
        + active_table + "#ytui";
    CHECK(!ytsteer::file_exists(conf));

    const RunResult installed = run_bin(fx, {"install"}, env);
    CHECK(!installed.timed_out);
    CHECK_INT(installed.exit_code, 0);
    CHECK_EQ(installed.out, std::string("installed\n"));
    CHECK_EQ(installed.err, std::string());
    CHECK(ytsteer::file_exists(conf));
    CHECK_EQ(read_or_empty(conf), l1 + "\n" + l2 + "\n");
    CHECK(!ytsteer::file_exists(backup));
    CHECK_EQ(read_or_empty(fx.p("dnsmasq_init.log")), "restart\n");
    CHECK_CONTAINS(read_or_empty(env.at("YTSTEER_LOG")), "dnsmasq nftset enabled");

    const RunResult removed = run_bin(fx, {"remove"}, env);
    CHECK(!removed.timed_out);
    CHECK_INT(removed.exit_code, 0);
    CHECK_EQ(removed.out, std::string("removed\n"));
    const std::string after_remove = read_or_empty(conf);
    CHECK_EQ(after_remove, std::string());
    CHECK(after_remove.find("nftset=") == std::string::npos);
    CHECK(!ytsteer::file_exists(backup));
    CHECK_INT(count_line_equal(read_or_empty(fx.p("dnsmasq_init.log")), "restart"), 2);
    CHECK_CONTAINS(read_or_empty(env.at("YTSTEER_LOG")), "dnsmasq nftset disabled");
}

bool sigterm_caught(pid_t pid) {
    std::string status;
    if (!ytsteer::read_file(
            "/proc/" + std::to_string(static_cast<long long>(pid)) + "/status", status)) {
        return false;
    }
    const std::string key = "SigCgt:";
    const std::size_t key_pos = status.find(key);
    if (key_pos == std::string::npos) {
        return false;
    }
    std::size_t pos = key_pos + key.size();
    while (pos < status.size() && (status[pos] == ' ' || status[pos] == '\t')) {
        ++pos;
    }
    const std::size_t start = pos;
    while (pos < status.size() && status[pos] != '\n' && status[pos] != '\r'
           && status[pos] != ' ' && status[pos] != '\t') {
        ++pos;
    }
    if (pos == start) {
        return false;
    }
    const std::string hex = status.substr(start, pos - start);
    const unsigned long long mask = std::strtoull(hex.c_str(), nullptr, 16);
    const unsigned long long term_bit = 1ULL << static_cast<unsigned int>(SIGTERM - 1);
    return (mask & term_bit) != 0;
}

void test_install_via_path(Fixture& fx) {
    const std::filesystem::path target = std::filesystem::canonical(YTSTEER_BIN);
    const std::filesystem::path path_dir = std::filesystem::path(fx.p("pathbin"));
    std::filesystem::create_directories(path_dir);
    const std::filesystem::path link = path_dir / "ytsteer";
    std::filesystem::create_symlink(target, link);

    std::map<std::string, std::string> env = fx.base_env();
    env["PATH"] = path_dir.string() + ":/usr/bin:/bin";
    CHECK(write_text(env.at("YTSTEER_DNSMASQ_CONF"), "server=127.0.0.1\n"));

    const RunResult installed = run_bin(fx, {"install"}, env, 20, "ytsteer", fx.base);
    CHECK(!installed.timed_out);
    CHECK_INT(installed.exit_code, 0);
    CHECK_EQ(installed.out, std::string("installed\n"));
    CHECK_EQ(installed.err, std::string());

    const std::string self = env.at("YTSTEER_SELF");
    CHECK(ytsteer::file_exists(self));
    struct stat self_stat{};
    CHECK(::stat(self.c_str(), &self_stat) == 0);
    CHECK(static_cast<int>(self_stat.st_mode & 0777) == 0755);
    const std::string source_data = read_or_empty(target.string());
    const std::string self_data = read_or_empty(self);
    CHECK(!source_data.empty());
    CHECK_EQ(self_data, source_data);
    CHECK_INT(self_stat.st_size, static_cast<long long>(source_data.size()));

    const RunResult uninstalled = run_bin(fx, {"uninstall"}, env, 20, "ytsteer", fx.base);
    CHECK(!uninstalled.timed_out);
    CHECK_INT(uninstalled.exit_code, 0);
    CHECK(!ytsteer::file_exists(self));
    CHECK(!ytsteer::file_exists(env.at("YTSTEER_INIT")));
}

void test_install_restores_state(Fixture& fx) {
    const std::map<std::string, std::string> env = fx.base_env();
    const int64_t now = ytsteer::epoch_now();
    CHECK(write_text(env.at("YTSTEER_IPMAP"),
                     "198.51.100.77 1 " + std::to_string(now) + "\n"));
    CHECK(write_text(env.at("YTSTEER_FRONTEND_STATE"), "203.0.113.99\n"));
    CHECK(write_text(env.at("YTSTEER_DNSMASQ_CONF"), "server=127.0.0.1\n"));

    const RunResult installed = run_bin(fx, {"install"}, env);
    CHECK(!installed.timed_out);
    CHECK_INT(installed.exit_code, 0);
    const std::string nft_log = read_or_empty(fx.p("nft.log"));
    CHECK(has_line(nft_log, "add element inet ytsteer yt4 { 198.51.100.77 }"));
    CHECK(has_line(nft_log, "add element inet ytsteer ytp1 { 198.51.100.77 }"));
    CHECK(has_line(nft_log, "flush set inet ytsteer ytui_pin"));
    CHECK(has_line(nft_log, "add element inet ytsteer ytui_pin { 203.0.113.99 }"));
    CHECK_CONTAINS(read_or_empty(env.at("YTSTEER_LOG")), "restore ipmap added=1");
}

void test_custom_table_dnsmasq(Fixture& fx) {
    std::map<std::string, std::string> env = fx.base_env();
    env["YTSTEER_TABLE"] = "customtable";
    const std::string conf = env.at("YTSTEER_DNSMASQ_CONF");
    const std::string original =
        "# keep me\n"
        "server=127.0.0.1\n"
        "nftset=/legacy.example/4#inet#ytsteer#yt4\n"
        "nftset=/legacy.example/4#inet#ytsteer#ytui\n";
    CHECK(write_text(conf, original));

    const std::string yt4_line = "nftset=/googlevideo.com/4#inet#customtable#yt4";
    const std::string ytui_line =
        "nftset=/youtube.com/youtubei.googleapis.com/ytimg.com/ggpht.com/youtu.be/4#inet#"
        "customtable#ytui";

    const RunResult installed = run_bin(fx, {"install"}, env);
    CHECK(!installed.timed_out);
    CHECK_INT(installed.exit_code, 0);
    const std::string after_install = read_or_empty(conf);
    CHECK(has_line(after_install, yt4_line));
    CHECK(has_line(after_install, ytui_line));
    CHECK_CONTAINS(after_install, "inet#customtable#yt4");
    CHECK_CONTAINS(after_install, "inet#customtable#ytui");
    CHECK(has_line(read_or_empty(fx.p("nft.log")), "add table inet customtable"));

    const RunResult removed = run_bin(fx, {"remove"}, env);
    CHECK(!removed.timed_out);
    CHECK_INT(removed.exit_code, 0);
    const std::string after_remove = read_or_empty(conf);
    CHECK(!has_line(after_remove, yt4_line));
    CHECK(!has_line(after_remove, ytui_line));
    CHECK(after_remove.find("inet#customtable#") == std::string::npos);
    CHECK(after_remove.find("inet#ytsteer#yt4") == std::string::npos);
    CHECK(after_remove.find("inet#ytsteer#ytui") == std::string::npos);
    CHECK_EQ(after_remove, std::string("# keep me\nserver=127.0.0.1\n"));
    CHECK(has_line(read_or_empty(fx.p("nft.log")), "delete table inet customtable"));
}

void test_daemon_sigterm(Fixture& fx) {
    const std::map<std::string, std::string> env = fx.base_env();
    const std::string out_path = fx.p(".daemon.out");
    const std::string err_path = fx.p(".daemon.err");
    const std::string log_path = env.at("YTSTEER_LOG");

    const pid_t pid = ::fork();
    if (pid < 0) {
        CHECK(false);
        return;
    }
    if (pid == 0) {
        redirect_child_io(out_path, err_path);
        apply_child_env(env);
        std::string bin = YTSTEER_BIN;
        std::string arg = "daemon";
        char* argv[] = {bin.data(), arg.data(), nullptr};
        ::execvp(bin.c_str(), argv);
        ::_exit(127);
    }

    bool started = false;
    bool handler_ready = false;
    bool reaped = false;
    int status = 0;
    const auto ready_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < ready_deadline) {
        int wait_status = 0;
        const pid_t waited = ::waitpid(pid, &wait_status, WNOHANG);
        if (waited == pid) {
            status = wait_status;
            reaped = true;
            break;
        }
        if (waited < 0 && errno != EINTR) {
            break;
        }
        if (started || read_or_empty(log_path).find("daemon start") != std::string::npos) {
            started = true;
        }
        if (started && sigterm_caught(pid)) {
            handler_ready = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    bool sent = false;
    if (!reaped) {
        sent = ::kill(pid, SIGTERM) == 0;
    }
    bool timed_out = false;
    if (!reaped) {
        const auto exit_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (;;) {
            int wait_status = 0;
            const pid_t waited = ::waitpid(pid, &wait_status, WNOHANG);
            if (waited == pid) {
                status = wait_status;
                reaped = true;
                break;
            }
            if (waited < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (std::chrono::steady_clock::now() >= exit_deadline) {
                timed_out = true;
                (void)::kill(pid, SIGKILL);
                while (::waitpid(pid, &wait_status, 0) < 0 && errno == EINTR) {
                }
                status = wait_status;
                reaped = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    CHECK(started);
    CHECK(handler_ready);
    CHECK(sent);
    CHECK(reaped);
    CHECK(!timed_out);
    if (reaped) {
        CHECK(WIFEXITED(status));
        CHECK(!WIFSIGNALED(status));
        CHECK_INT(WIFEXITED(status) ? WEXITSTATUS(status) : -1, 0);
    }

    CHECK(!ytsteer::file_exists(env.at("YTSTEER_PENDING")));
    CHECK(!std::filesystem::exists(fx.p("tmp/ytsteer.front.lock")));
    CHECK(!std::filesystem::exists(fx.p("tmp/ytsteer.disc.lock")));
    const std::string pid_text = std::to_string(static_cast<long long>(pid));
    CHECK(!ytsteer::file_exists(fx.p("tmp/ytsteer." + pid_text + ".mon.pid")));
    CHECK(!ytsteer::file_exists(fx.p("tmp/ytsteer." + pid_text + ".fifo")));
    bool leftover_lock = false;
    for (const auto& entry : std::filesystem::directory_iterator(env.at("YTSTEER_TMP_DIR"))) {
        const std::string name = entry.path().filename().string();
        if (name.rfind("ytsteer.", 0) == 0
            && name.compare(name.size() - 5, 5, ".lock") == 0) {
            leftover_lock = true;
        }
    }
    CHECK(!leftover_lock);
}

void test_install_steer_off(Fixture& fx) {
    std::map<std::string, std::string> env = fx.base_env();
    env["YTSTEER_STEER"] = "0";
    CHECK(write_text(env.at("YTSTEER_DNSMASQ_CONF"), "port=53\n"));

    const RunResult installed = run_bin(fx, {"install"}, env);
    CHECK(!installed.timed_out);
    CHECK_INT(installed.exit_code, 0);

    const std::string init_body = read_or_empty(env.at("YTSTEER_INIT"));
    CHECK_CONTAINS(init_body, "procd_open_instance ytsteer");
    CHECK_CONTAINS(init_body, "procd_set_param env YTSTEER_STEER=0");
    CHECK(init_body.find("YTSTEER_QUIC_BLOCK=0") == std::string::npos);
    CHECK(init_body.find("procd_open_instance dnsdelay") == std::string::npos);
    CHECK(init_body.find("--qnum=301") == std::string::npos);

    const RunResult refreshed = run_bin(fx, {"refresh"}, env, 30);
    CHECK(!refreshed.timed_out);
    CHECK_INT(refreshed.exit_code, 0);
    const std::string batch = read_or_empty(fx.p("nft_batch.log"));
    CHECK(has_line(batch, "flush chain inet ytsteer pre"));
    CHECK(has_line(batch, "flush chain inet ytsteer post"));
    CHECK(has_line(batch, "flush chain inet ytsteer dnsdelay"));
    CHECK(batch.find("udp dport 443 counter reject") != std::string::npos);
    CHECK(batch.find("numgen") == std::string::npos);
    CHECK(batch.find("snat") == std::string::npos);
    CHECK(batch.find("queue num 301") == std::string::npos);
    CHECK(!ytsteer::file_exists(fx.p("ip.log")));
}

void test_install_steer_off_quic_off(Fixture& fx) {
    std::map<std::string, std::string> env = fx.base_env();
    env["YTSTEER_STEER"] = "0";
    env["YTSTEER_QUIC_BLOCK"] = "0";
    CHECK(write_text(env.at("YTSTEER_DNSMASQ_CONF"), "port=53\n"));

    const RunResult installed = run_bin(fx, {"install"}, env);
    CHECK(!installed.timed_out);
    CHECK_INT(installed.exit_code, 0);

    const std::string init_body = read_or_empty(env.at("YTSTEER_INIT"));
    CHECK_CONTAINS(init_body, "procd_open_instance ytsteer");
    CHECK_CONTAINS(init_body, "procd_set_param env YTSTEER_STEER=0");
    CHECK_CONTAINS(init_body, "procd_set_param env YTSTEER_QUIC_BLOCK=0");
    CHECK(init_body.find("procd_open_instance dnsdelay") == std::string::npos);
    CHECK(init_body.find("--qnum=301") == std::string::npos);

    const RunResult refreshed = run_bin(fx, {"refresh"}, env, 30);
    CHECK(!refreshed.timed_out);
    CHECK_INT(refreshed.exit_code, 0);
    const std::string batch = read_or_empty(fx.p("nft_batch.log"));
    CHECK(has_line(batch, "flush chain inet ytsteer pre"));
    CHECK(has_line(batch, "flush chain inet ytsteer post"));
    CHECK(has_line(batch, "flush chain inet ytsteer dnsdelay"));
    CHECK(batch.find("udp dport 443") == std::string::npos);
    CHECK(batch.find("numgen") == std::string::npos);
    CHECK(batch.find("snat") == std::string::npos);
    CHECK(batch.find("queue num 301") == std::string::npos);
    CHECK(!ytsteer::file_exists(fx.p("ip.log")));
}

}  // namespace

int main() {
    try {
        {
            Fixture fx;
            test_cli(fx);
        }
        {
            Fixture fx;
            test_install_remove_uninstall(fx);
        }
        {
            Fixture fx;
            test_status(fx);
        }
        {
            Fixture fx;
            test_refresh_no_apply(fx);
        }
        {
            Fixture fx;
            test_refresh_apply(fx);
        }
        {
            Fixture fx;
            test_frontend_direct(fx);
        }
        {
            Fixture fx;
            test_install_via_path(fx);
        }
        {
            Fixture fx;
            test_install_restores_state(fx);
        }
        {
            Fixture fx;
            test_custom_table_dnsmasq(fx);
        }
        {
            Fixture fx;
            test_install_self_failure(fx);
        }
        {
            Fixture fx;
            test_install_init_failure(fx);
        }
        {
            Fixture fx;
            check_install_missing_dnsmasq_conf(fx, "ytsteer");
        }
        {
            Fixture fx;
            check_install_missing_dnsmasq_conf(fx, "customtable");
        }
        {
            Fixture fx;
            test_daemon_sigterm(fx);
        }
        {
            Fixture fx;
            test_install_steer_off(fx);
        }
        {
            Fixture fx;
            test_install_steer_off_quic_off(fx);
        }
        std::cout << "integration_tests: " << g_checks << " checks, " << g_failures
                  << " failures\n";
    } catch (const std::exception& error) {
        std::cerr << "integration_tests: exception: " << error.what() << '\n';
        return 1;
    }
    return g_failures == 0 ? 0 : 1;
}
