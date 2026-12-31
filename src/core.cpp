#include "core.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

namespace ytsteer {

namespace {

const char* env_nonempty(const char* name) {
    const char* v = std::getenv(name);  // NOLINT(concurrency-mt-unsafe)
    if (v == nullptr || *v == '\0') {
        return nullptr;
    }
    return v;
}

void set_env_string(const char* name, std::string& target) {
    if (const char* v = env_nonempty(name)) {
        target = v;
    }
}

bool parse_double_strict(const char* text, double& out) {
    if (text == nullptr || *text == '\0') {
        return false;
    }
    errno = 0;
    char* end = nullptr;  // NOLINT(misc-const-correctness)
    const double value = std::strtod(text, &end);
    if (end == text || *end != '\0' || errno == ERANGE) {
        return false;
    }
    out = value;
    return true;
}

bool parse_int_strict(const char* text, int& out) {
    if (text == nullptr || *text == '\0') {
        return false;
    }
    errno = 0;
    char* end = nullptr;  // NOLINT(misc-const-correctness)
    const long value = std::strtol(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE) {
        return false;
    }
    if (value < -2147483647L - 1L || value > 2147483647L) {
        return false;
    }
    out = static_cast<int>(value);
    return true;
}

void set_env_double(const char* name, double& target) {
    if (const char* v = env_nonempty(name)) {
        double parsed = 0.0;
        if (parse_double_strict(v, parsed)) {
            target = parsed;
        }
    }
}

void set_env_bool(const char* name, bool& target) {
    const char* v = env_nonempty(name);
    if (v == nullptr) {
        return;
    }
    std::string lower(v);
    for (char& ch : lower) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    if (lower == "0" || lower == "false" || lower == "no" || lower == "off") {
        target = false;
    } else if (lower == "1" || lower == "true" || lower == "yes" || lower == "on") {
        target = true;
    }
}

bool parse_blocks(const char* text, std::vector<int>& out) {
    std::istringstream stream(text);
    std::vector<int> parsed;
    std::string token;
    while (stream >> token) {
        int value = 0;
        if (!parse_int_strict(token.c_str(), value)) {
            return false;
        }
        parsed.push_back(value);
    }
    if (parsed.empty()) {
        return false;
    }
    out = std::move(parsed);
    return true;
}

bool write_all(int fd, const char* data, size_t len) {
    size_t offset = 0;
    while (offset < len) {
        const ssize_t written = ::write(fd, data + offset, len - offset);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (written == 0) {
            return false;
        }
        offset += static_cast<size_t>(written);
    }
    return true;
}

void ensure_sigpipe_ignored() {
    static std::once_flag flag;
    std::call_once(flag, []() { (void)std::signal(SIGPIPE, SIG_IGN); });
}

int open_fd(const char* path, int flags, mode_t mode) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    return ::open(path, flags, mode);
}

int get_status_flags(int fd) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    return ::fcntl(fd, F_GETFL);
}

void set_status_flags(int fd, int flags) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
    (void)::fcntl(fd, F_SETFL, flags);
}

void close_fd(int& fd) {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

void remove_tree(const std::string& path) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) {
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        DIR* dir = ::opendir(path.c_str());
        if (dir != nullptr) {
            const struct dirent* entry = nullptr;
            while ((entry = ::readdir(dir)) != nullptr) {  // NOLINT(concurrency-mt-unsafe)
                const char* name = &entry->d_name[0];
                if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) {
                    continue;
                }
                remove_tree(path + "/" + name);
            }
            ::closedir(dir);
        }
        ::rmdir(path.c_str());
        return;
    }
    ::unlink(path.c_str());
}

std::string make_temp_path(const std::string& path) {
    static std::atomic<unsigned long> counter_source{0};
    const unsigned long counter = counter_source.fetch_add(1, std::memory_order_relaxed);
    return path + ".ytsteer.tmp." + std::to_string(static_cast<long long>(::getpid())) + "."
           + std::to_string(counter);
}

std::string trim_last_800_lines(const std::string& content) {
    if (content.empty()) {
        return content;
    }
    const size_t target = content.back() == '\n' ? 801 : 800;
    size_t count = 0;
    for (size_t i = content.size(); i > 0; --i) {
        if (content.at(i - 1) == '\n') {
            ++count;
            if (count == target) {
                return content.substr(i);
            }
        }
    }
    return content;
}

}  // namespace

Config Config::from_env() {
    Config cfg;
    set_env_string("LAN", cfg.lan);
    set_env_string("LANIF", cfg.lan_if);
    set_env_string("WANIF", cfg.wan_if);
    set_env_string("SNI", cfg.sni);
    if (const char* blocks = env_nonempty("BLOCKS")) {
        std::vector<int> parsed;
        if (parse_blocks(blocks, parsed)) {
            cfg.blocks = std::move(parsed);
        }
    }
    set_env_double("PROBE_TIMEOUT", cfg.probe_timeout);
    set_env_double("CLASSIFY_TIMEOUT", cfg.classify_timeout);
    set_env_string("FRONTEND_STATE", cfg.frontend_state_path);
    set_env_string("YTSTEER_TABLE", cfg.table);
    set_env_string("YTSTEER_SELF", cfg.self_path);
    set_env_string("YTSTEER_INIT", cfg.init_path);
    set_env_string("YTSTEER_LOG", cfg.log_path);
    set_env_string("YTSTEER_STATE", cfg.state_path);
    set_env_string("YTSTEER_IPMAP", cfg.ipmap_path);
    set_env_string("YTSTEER_BAD", cfg.bad_path);
    set_env_string("YTSTEER_FRONTEND_STATE", cfg.frontend_state_path);
    set_env_string("YTSTEER_FRONTEND_LEGACY_CONF", cfg.frontend_legacy_conf_path);
    set_env_string("YTSTEER_DNSMASQ_CONF", cfg.dnsmasq_conf_path);
    set_env_string("YTSTEER_DNSMASQ_INIT", cfg.dnsmasq_init_path);
    set_env_string("YTSTEER_TMP_DIR", cfg.tmp_dir);
    cfg.frontend_fails_path = cfg.tmp_dir + "/ytsteer.frontend.fails";
    cfg.pending_path = cfg.tmp_dir + "/ytsteer.pending";
    set_env_string("YTSTEER_FRONTEND_FAILS", cfg.frontend_fails_path);
    set_env_string("YTSTEER_PENDING", cfg.pending_path);
    set_env_string("YTSTEER_NFT_BIN", cfg.nft_bin);
    set_env_string("YTSTEER_IP_BIN", cfg.ip_bin);
    set_env_string("YTSTEER_NSLOOKUP_BIN", cfg.nslookup_bin);
    set_env_string("YTSTEER_DNSMASQ_BIN", cfg.dnsmasq_bin);
    set_env_bool("YTSTEER_STEER", cfg.steer);
    set_env_bool("YTSTEER_QUIC_BLOCK", cfg.quic_block);
    return cfg;
}

Logger::Logger(std::string path)
    : path_(std::move(path)) {}

void Logger::write(const std::string& message) {
    const std::scoped_lock guard(mutex_);
    std::string line = log_now();
    line += ' ';
    line += message;
    line += '\n';
    const int fd = open_fd(path_.c_str(), O_WRONLY | O_CREAT | O_APPEND, static_cast<mode_t>(0644));
    if (fd < 0) {
        return;
    }
    write_all(fd, line.data(), line.size());
    ::close(fd);
    struct stat st{};
    if (::stat(path_.c_str(), &st) == 0 && st.st_size > 262144) {
        std::string content;
        if (read_file(path_, content)) {
            const std::string trimmed = trim_last_800_lines(content);
            write_file(path_, trimmed);
        }
    }
}

std::string log_now() {
    const std::time_t now = std::time(nullptr);
    struct tm tm_value{};
    if (::localtime_r(&now, &tm_value) == nullptr) {
        return "";
    }
    std::array<char, 32> buffer{};
    if (std::strftime(buffer.data(), buffer.size(), "%Y-%m-%d %H:%M:%S", &tm_value) == 0) {
        return "";
    }
    return {buffer.data()};
}

int64_t epoch_now() {
    return static_cast<int64_t>(std::time(nullptr));
}

double uptime_seconds() {
    std::string content;
    if (!read_file("/proc/uptime", content)) {
        return 0.0;
    }
    const char* begin = content.c_str();
    char* end = nullptr;  // NOLINT(misc-const-correctness)
    errno = 0;
    const double value = std::strtod(begin, &end);
    if (end == begin || errno == ERANGE) {
        return 0.0;
    }
    return value;
}

CommandResult run_command(const std::vector<std::string>& args, const std::string& stdin_data) {
    CommandResult result;
    if (args.empty()) {
        return result;
    }
    ensure_sigpipe_ignored();

    std::array<int, 2> in_pipe = {-1, -1};
    std::array<int, 2> out_pipe = {-1, -1};
    std::array<int, 2> err_pipe = {-1, -1};
    std::array<int, 2> exec_pipe = {-1, -1};

    const auto cleanup_pipes = [&]() {
        const auto cleanup_pair = [](std::array<int, 2>& p) {
            if (p.at(0) >= 0) {
                ::close(p.at(0));
                p.at(0) = -1;
            }
            if (p.at(1) >= 0) {
                ::close(p.at(1));
                p.at(1) = -1;
            }
        };
        cleanup_pair(in_pipe);
        cleanup_pair(out_pipe);
        cleanup_pair(err_pipe);
        cleanup_pair(exec_pipe);
    };

    if (::pipe2(in_pipe.data(), O_CLOEXEC) != 0 || ::pipe2(out_pipe.data(), O_CLOEXEC) != 0
        || ::pipe2(err_pipe.data(), O_CLOEXEC) != 0 || ::pipe2(exec_pipe.data(), O_CLOEXEC) != 0) {
        cleanup_pipes();
        return result;
    }

    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const auto& arg : args) {
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
        argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);

    const pid_t pid = ::fork();
    if (pid < 0) {
        cleanup_pipes();
        return result;
    }
    if (pid == 0) {
        if (::dup2(in_pipe.at(0), STDIN_FILENO) < 0) {
            _exit(127);
        }
        if (::dup2(out_pipe.at(1), STDOUT_FILENO) < 0) {
            _exit(127);
        }
        if (::dup2(err_pipe.at(1), STDERR_FILENO) < 0) {
            _exit(127);
        }
        ::close(in_pipe.at(0));
        ::close(in_pipe.at(1));
        ::close(out_pipe.at(0));
        ::close(out_pipe.at(1));
        ::close(err_pipe.at(0));
        ::close(err_pipe.at(1));
        ::close(exec_pipe.at(0));
        ::execvp(argv.at(0), argv.data());
        const int exec_errno = errno;
        const ssize_t ignored = ::write(exec_pipe.at(1), &exec_errno, sizeof(exec_errno));
        (void)ignored;
        _exit(127);
    }

    ::close(in_pipe.at(0));
    in_pipe.at(0) = -1;
    ::close(out_pipe.at(1));
    out_pipe.at(1) = -1;
    ::close(err_pipe.at(1));
    err_pipe.at(1) = -1;
    ::close(exec_pipe.at(1));
    exec_pipe.at(1) = -1;

    int child_errno = 0;
    ssize_t exec_read = 0;
    do {
        exec_read = ::read(exec_pipe.at(0), &child_errno, sizeof(child_errno));
    } while (exec_read < 0 && errno == EINTR);
    close_fd(exec_pipe.at(0));
    if (std::cmp_equal(exec_read, sizeof(child_errno))) {
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        close_fd(in_pipe.at(1));
        close_fd(out_pipe.at(0));
        close_fd(err_pipe.at(0));
        result.started = false;
        result.exit_code = -1;
        return result;
    }

    result.started = true;

    if (stdin_data.empty()) {
        close_fd(in_pipe.at(1));
    } else {
        const int fl = get_status_flags(in_pipe.at(1));
        if (fl >= 0) {
            set_status_flags(
                in_pipe.at(1),
                static_cast<int>(static_cast<unsigned>(fl) | static_cast<unsigned>(O_NONBLOCK)));
        }
    }
    for (const int fd : {out_pipe.at(0), err_pipe.at(0)}) {
        const int fl = get_status_flags(fd);
        if (fl >= 0) {
            set_status_flags(
                fd,
                static_cast<int>(static_cast<unsigned>(fl) | static_cast<unsigned>(O_NONBLOCK)));
        }
    }

    size_t stdin_offset = 0;
    bool out_open = out_pipe.at(0) >= 0;
    bool err_open = err_pipe.at(0) >= 0;
    bool in_open = in_pipe.at(1) >= 0;
    std::array<char, 8192> buffer{};

    while (out_open || err_open || in_open) {
        std::array<struct pollfd, 3> fds{};
        nfds_t count = 0;
        int idx_in = -1;
        int idx_out = -1;
        int idx_err = -1;
        if (in_open) {
            idx_in = static_cast<int>(count);
            fds.at(static_cast<size_t>(count)).fd = in_pipe.at(1);
            fds.at(static_cast<size_t>(count)).events = POLLOUT;
            fds.at(static_cast<size_t>(count)).revents = 0;
            ++count;
        }
        if (out_open) {
            idx_out = static_cast<int>(count);
            fds.at(static_cast<size_t>(count)).fd = out_pipe.at(0);
            fds.at(static_cast<size_t>(count)).events = POLLIN;
            fds.at(static_cast<size_t>(count)).revents = 0;
            ++count;
        }
        if (err_open) {
            idx_err = static_cast<int>(count);
            fds.at(static_cast<size_t>(count)).fd = err_pipe.at(0);
            fds.at(static_cast<size_t>(count)).events = POLLIN;
            fds.at(static_cast<size_t>(count)).revents = 0;
            ++count;
        }
        const int ready = ::poll(fds.data(), count, -1);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (idx_in >= 0) {
            const short rev = fds.at(static_cast<size_t>(idx_in)).revents;
            const auto rev_bits = static_cast<unsigned>(rev);
            if ((rev_bits & static_cast<unsigned>(POLLOUT)) != 0U) {
                const ssize_t written = ::write(in_pipe.at(1),
                                                stdin_data.data() + stdin_offset,
                                                stdin_data.size() - stdin_offset);
                if (written > 0) {
                    stdin_offset += static_cast<size_t>(written);
                    if (stdin_offset >= stdin_data.size()) {
                        close_fd(in_pipe.at(1));
                        in_open = false;
                    }
                } else if (written < 0 && errno != EAGAIN && errno != EWOULDBLOCK
                           && errno != EINTR) {
                    close_fd(in_pipe.at(1));
                    in_open = false;
                }
            }
            if (in_open
                && (rev_bits
                    & (static_cast<unsigned>(POLLERR) | static_cast<unsigned>(POLLHUP)
                       | static_cast<unsigned>(POLLNVAL)))
                       != 0U) {
                close_fd(in_pipe.at(1));
                in_open = false;
            }
        }
        const auto drain = [&](int fd, int idx, bool& open, std::string& target) {
            if (idx < 0) {
                return;
            }
            const short rev = fds.at(static_cast<size_t>(idx)).revents;
            const auto rev_bits = static_cast<unsigned>(rev);
            if ((rev_bits
                 & (static_cast<unsigned>(POLLIN) | static_cast<unsigned>(POLLHUP)
                    | static_cast<unsigned>(POLLERR) | static_cast<unsigned>(POLLNVAL)))
                == 0U) {
                return;
            }
            for (;;) {
                const ssize_t n = ::read(fd, buffer.data(), buffer.size());
                if (n > 0) {
                    target.append(buffer.data(), static_cast<size_t>(n));
                    continue;
                }
                if (n == 0) {
                    close_fd(fd);
                    open = false;
                    return;
                }
                if (errno == EINTR) {
                    continue;
                }
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    return;
                }
                close_fd(fd);
                open = false;
                return;
            }
        };
        drain(out_pipe.at(0), idx_out, out_open, result.out);
        drain(err_pipe.at(0), idx_err, err_open, result.err);
    }

    close_fd(in_pipe.at(1));
    close_fd(out_pipe.at(0));
    close_fd(err_pipe.at(0));

    int status = 0;
    pid_t waited = 0;
    do {
        waited = ::waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited < 0) {
        result.started = false;
        result.exit_code = -1;
        return result;
    }
    if (WIFEXITED(status)) {
        result.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        result.exit_code = 128 + WTERMSIG(status);
    } else {
        result.exit_code = -1;
    }
    return result;
}

bool run_command_quiet(const std::vector<std::string>& args) {
    const CommandResult result = run_command(args);
    return result.started && result.exit_code == 0;
}

bool read_file(const std::string& path, std::string& out) {
    out.clear();
    const int fd = open_fd(path.c_str(), O_RDONLY, 0);
    if (fd < 0) {
        return false;
    }
    std::array<char, 8192> buffer{};
    for (;;) {
        const ssize_t n = ::read(fd, buffer.data(), buffer.size());
        if (n > 0) {
            out.append(buffer.data(), static_cast<size_t>(n));
            continue;
        }
        if (n == 0) {
            ::close(fd);
            return true;
        }
        if (errno == EINTR) {
            continue;
        }
        ::close(fd);
        out.clear();
        return false;
    }
}

bool file_exists(const std::string& path) {
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) {
        return false;
    }
    return S_ISREG(st.st_mode);
}

bool write_file(const std::string& path, const std::string& data, unsigned int mode) {
    const int fd = open_fd(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, static_cast<mode_t>(mode));
    if (fd < 0) {
        return false;
    }
    bool ok = write_all(fd, data.data(), data.size());
    if (::close(fd) != 0) {
        ok = false;
    }
    return ok;
}

bool write_file_atomic(const std::string& path, const std::string& data, unsigned int mode) {
    const std::string temp = make_temp_path(path);
    const int fd = open_fd(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL, static_cast<mode_t>(mode));
    if (fd < 0) {
        return false;
    }
    bool ok = write_all(fd, data.data(), data.size());
    if (::fchmod(fd, static_cast<mode_t>(mode)) != 0) {
        ok = false;
    }
    if (::close(fd) != 0) {
        ok = false;
    }
    if (!ok) {
        ::unlink(temp.c_str());
        return false;
    }
    if (::rename(temp.c_str(), path.c_str()) != 0) {
        ::unlink(temp.c_str());
        return false;
    }
    return true;
}

bool remove_file(const std::string& path) {
    if (::unlink(path.c_str()) == 0) {
        return true;
    }
    return errno == ENOENT;
}

bool lock_acquire(const std::string& tmp_dir, const std::string& name, int stale_secs) {
    const std::string path = tmp_dir + "/ytsteer." + name + ".lock";
    if (::mkdir(path.c_str(), 0755) == 0) {
        return true;
    }
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) {
        return false;
    }
    const int64_t age = epoch_now() - static_cast<int64_t>(st.st_mtime);
    if (age > static_cast<int64_t>(stale_secs)) {
        remove_tree(path);
        return ::mkdir(path.c_str(), 0755) == 0;
    }
    return false;
}

void lock_release(const std::string& tmp_dir, const std::string& name) {
    const std::string path = tmp_dir + "/ytsteer." + name + ".lock";
    remove_tree(path);
}

void sleep_seconds(double seconds) {
    if (!(seconds > 0.0)) {
        return;
    }
    struct timespec start{};
    ::clock_gettime(CLOCK_MONOTONIC, &start);
    const double end =
        static_cast<double>(start.tv_sec) + static_cast<double>(start.tv_nsec) / 1e9 + seconds;
    for (;;) {
        struct timespec now{};
        ::clock_gettime(CLOCK_MONOTONIC, &now);
        const double current =
            static_cast<double>(now.tv_sec) + static_cast<double>(now.tv_nsec) / 1e9;
        const double remaining = end - current;
        if (remaining <= 0.0) {
            return;
        }
        struct timespec req{};
        req.tv_sec = static_cast<time_t>(remaining);
        double frac = remaining - static_cast<double>(req.tv_sec);
        if (frac < 0.0) {
            frac = 0.0;
        }
        req.tv_nsec = static_cast<long>(frac * 1e9);
        if (req.tv_nsec < 0) {
            req.tv_nsec = 0;
        }
        if (req.tv_nsec > 999999999L) {
            req.tv_nsec = 999999999L;
        }
        if (req.tv_sec == 0 && req.tv_nsec == 0) {
            req.tv_nsec = 1;
        }
        struct timespec rem{};
        const int rc = ::nanosleep(&req, &rem);
        if (rc == 0) {
            return;
        }
        if (errno == EINTR) {
            continue;
        }
        return;
    }
}

}  // namespace ytsteer
