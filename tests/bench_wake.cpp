// End-to-end wake and resident-memory benchmark.
//
// Starts a hidden resident instance in an isolated runtime directory (with the
// host Wayland socket linked in when present), then measures two ways to wake
// it: the `popterm --show` client and a raw `show` command on the Unix socket.
// Both report the end-to-end time from the client action to the daemon's
// `bench: show -> first frame` log line plus the daemon's internal
// `show -> first frame` stage, so IPC and event-loop overhead stay visible.
// It also samples RSS/PSS/Anonymous/Private Dirty at hidden and post-operation
// checkpoints on Linux.
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifndef POPTERM_BENCH_SOURCE_DIR
#define POPTERM_BENCH_SOURCE_DIR "."
#endif

namespace {

using Clock = std::chrono::steady_clock;

int64_t nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               Clock::now().time_since_epoch())
        .count();
}

double nsToMs(int64_t ns) { return static_cast<double>(ns) / 1e6; }

std::string trim(std::string_view text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end &&
           (text[begin] == ' ' || text[begin] == '\t' ||
            text[begin] == '\r' || text[begin] == '\n')) {
        ++begin;
    }
    while (end > begin &&
           (text[end - 1] == ' ' || text[end - 1] == '\t' ||
            text[end - 1] == '\r' || text[end - 1] == '\n')) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

std::string envValue(const char* name) {
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string{};
}

bool isTruthy(std::string_view value) {
    std::string lowered;
    lowered.reserve(value.size());
    for (const char c : value) {
        lowered.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    }
    return lowered == "1" || lowered == "true" || lowered == "yes" ||
           lowered == "on";
}

struct Options {
    std::string binary;
    std::string config;
    int runs = 10;
    int warmup = 2;
    int timeoutSec = 10;
    std::string keepLogs;
    bool fastPrompt = false;
};

void printUsage() {
    std::printf(
        "popterm wake and resident-memory benchmark.\n"
        "\n"
        "Usage: popterm_bench_wake [options]\n"
        "\n"
        "  --binary <path>   popterm binary to run (default: next to this\n"
        "                    benchmark, or build/popterm)\n"
        "  --config <path>   config copied into the sandbox\n"
        "                    (default: examples/config.toml)\n"
        "  --fast-prompt     rewrite the copied config to shell = \"/bin/sh\"\n"
        "  --runs <n>        measured wake cycles per mode (default: 10)\n"
        "  --warmup <n>      discarded cycles per mode (default: 2)\n"
        "  --timeout <sec>   per-wait timeout (default: 10)\n"
        "  --keep-logs <dir> keep the daemon log in <dir>/popterm.log\n"
        "  -h, --help        show this help\n"
        "\n"
        "The resident process is sampled at hidden startup, after show/hide,\n"
        "while settings are open, and after settings close. On Linux the\n"
        "memory columns come from /proc/<pid>/status and smaps_rollup; the\n"
        "resident pid is sampled, not its shell child.\n");
}

bool parsePositiveInt(const char* text, int* out) {
    if (!text || *text == '\0') return false;
    char* end = nullptr;
    errno = 0;
    const long value = std::strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value <= 0 ||
        value > 1000000) {
        return false;
    }
    *out = static_cast<int>(value);
    return true;
}

bool parseNonNegativeInt(const char* text, int* out) {
    if (!text || *text == '\0') return false;
    char* end = nullptr;
    errno = 0;
    const long value = std::strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value < 0 ||
        value > 1000000) {
        return false;
    }
    *out = static_cast<int>(value);
    return true;
}

std::string defaultBinaryPath(const char* argv0) {
    std::error_code ec;
    std::filesystem::path exe = std::filesystem::absolute(argv0, ec);
    if (ec) return {};
    exe = exe.lexically_normal();
    const std::filesystem::path dir = exe.parent_path();
    const std::filesystem::path direct = dir / "popterm";
    if (::access(direct.c_str(), X_OK) == 0) return direct.string();
#if defined(__APPLE__)
    const std::filesystem::path bundle =
        dir / "popterm.app/Contents/MacOS/popterm";
    if (::access(bundle.c_str(), X_OK) == 0) return bundle.string();
#endif
    return direct.string();
}

std::string rewriteFastPrompt(const std::string& text) {
    std::istringstream in(text);
    std::ostringstream out;
    std::string line;
    bool inTerm = false;
    bool done = false;
    while (std::getline(in, line)) {
        const std::string trimmed = trim(line);
        if (!trimmed.empty() && trimmed.front() == '[') {
            if (inTerm && !done) {
                out << "shell = \"/bin/sh\"\n";
                done = true;
            }
            inTerm = trimmed == "[term]";
        } else if (inTerm && !done) {
            const size_t equals = trimmed.find('=');
            if (equals != std::string::npos &&
                trim(trimmed.substr(0, equals)) == "shell") {
                out << "shell = \"/bin/sh\"\n";
                done = true;
                continue;
            }
        }
        out << line << '\n';
    }
    if (!done) {
        if (!inTerm) out << "\n[term]\n";
        out << "shell = \"/bin/sh\"\n";
    }
    return out.str();
}

bool sendAll(int fd, std::string_view data) {
    size_t offset = 0;
    while (offset < data.size()) {
#ifdef MSG_NOSIGNAL
        const ssize_t n = ::send(fd, data.data() + offset,
                                 data.size() - offset, MSG_NOSIGNAL);
#else
        const ssize_t n =
            ::send(fd, data.data() + offset, data.size() - offset, 0);
#endif
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        offset += static_cast<size_t>(n);
    }
    return true;
}

bool fillSockAddr(const std::string& path, sockaddr_un* addr) {
    if (path.empty() || path.size() >= sizeof(addr->sun_path)) return false;
    std::memset(addr, 0, sizeof(*addr));
    addr->sun_family = AF_UNIX;
    std::memcpy(addr->sun_path, path.c_str(), path.size() + 1);
    return true;
}

struct LogEvent {
    std::string text;
    int64_t seenNs = 0;
};

struct MemValues {
    std::optional<double> rss;
    std::optional<double> pss;
    std::optional<double> anonymous;
    std::optional<double> privateDirty;
};

bool readProcKb(const std::string& path, const char* key, double* outMiB) {
    std::ifstream in(path);
    if (!in) return false;
    const size_t keyLength = std::strlen(key);
    std::string line;
    while (std::getline(in, line)) {
        if (line.size() < keyLength ||
            line.compare(0, keyLength, key) != 0) {
            continue;
        }
        const char* start = line.c_str() + keyLength;
        while (*start == ' ' || *start == '\t') ++start;
        char* end = nullptr;
        const double value = std::strtod(start, &end);
        if (end == start) continue;
        *outMiB = value / 1024.0;
        return true;
    }
    return false;
}

MemValues readMemory(pid_t pid) {
    MemValues values;
#if defined(__linux__)
    const std::string base = "/proc/" + std::to_string(pid);
    double rss = 0.0;
    if (readProcKb(base + "/status", "VmRSS:", &rss)) values.rss = rss;
    double anonStatus = 0.0;
    const bool hasAnonStatus =
        readProcKb(base + "/status", "RssAnon:", &anonStatus);
    double pss = 0.0;
    if (readProcKb(base + "/smaps_rollup", "Pss:", &pss)) values.pss = pss;
    double anon = 0.0;
    if (readProcKb(base + "/smaps_rollup", "Anonymous:", &anon)) {
        values.anonymous = anon;
    } else if (hasAnonStatus) {
        values.anonymous = anonStatus;
    }
    double dirty = 0.0;
    if (readProcKb(base + "/smaps_rollup", "Private_Dirty:", &dirty)) {
        values.privateDirty = dirty;
    }
#else
    const std::string command =
        "ps -o rss= -p " + std::to_string(static_cast<long long>(pid));
    FILE* pipe = ::popen(command.c_str(), "r");
    if (pipe != nullptr) {
        long rssKb = 0;
        if (std::fscanf(pipe, "%ld", &rssKb) == 1) {
            values.rss = static_cast<double>(rssKb) / 1024.0;
        }
        ::pclose(pipe);
    }
#endif
    return values;
}

struct Stats {
    double min = 0.0;
    double median = 0.0;
    double max = 0.0;
    bool valid = false;
};

Stats computeStats(std::vector<double> values) {
    Stats stats;
    if (values.empty()) return stats;
    std::sort(values.begin(), values.end());
    stats.min = values.front();
    stats.max = values.back();
    if (values.size() % 2 == 1) {
        stats.median = values[values.size() / 2];
    } else {
        stats.median =
            (values[values.size() / 2 - 1] + values[values.size() / 2]) / 2.0;
    }
    stats.valid = true;
    return stats;
}

void printStatsRow(const char* label, const Stats& stats) {
    if (!stats.valid) {
        std::printf("%-42s %8s %8s %8s\n", label, "-", "-", "-");
        return;
    }
    std::printf("%-42s %8.2f %8.2f %8.2f\n", label, stats.min,
                stats.median, stats.max);
}

class Benchmark {
public:
    explicit Benchmark(Options options) : opt_(std::move(options)) {}
    ~Benchmark() { cleanup(); }

    Benchmark(const Benchmark&) = delete;
    Benchmark& operator=(const Benchmark&) = delete;

    const std::string& error() const { return error_; }

    bool run() {
        if (!prepare()) return false;
        if (!startDaemon()) return false;
        if (!waitForStartup()) return false;
        std::printf("video driver: %s\n", driver_.c_str());
        if (!renderer_.empty()) std::printf("renderer: %s\n", renderer_.c_str());
        std::printf("\n");

        if (!sampleMemory("hidden startup")) return false;

        if (!measureMode(/*clientMode=*/true, "client --show")) return false;
        if (!measureMode(/*clientMode=*/false, "raw IPC show")) return false;

        if (!sleepDrain(150)) return false;
        if (!sampleMemory("hidden after show/hide")) return false;

        if (!openAndSampleSettings()) return false;
        return true;
    }

    void printDiagnostics() const {
        std::fprintf(stderr, "bench-wake: %s\n", error_.c_str());
        const size_t first =
            events_.size() > 20 ? events_.size() - 20 : 0;
        for (size_t i = first; i < events_.size(); ++i) {
            std::fprintf(stderr, "%s\n", events_[i].text.c_str());
        }
    }

private:
    bool fail(std::string message) {
        if (error_.empty()) error_ = std::move(message);
        return false;
    }

    bool prepare() {
        // Match the host's Wayland setup before replacing XDG_RUNTIME_DIR for
        // the isolated instance.
        hostXdgRuntimeDir_ = envValue("XDG_RUNTIME_DIR");
        const std::string hostDisplay = envValue("WAYLAND_DISPLAY");
        const std::string sessionType = envValue("XDG_SESSION_TYPE");
        const std::string explicitVideo = envValue("SDL_VIDEODRIVER");
        const std::string explicitXwayland = envValue("POPTERM_XWAYLAND");

        const bool hostWayland =
            !hostDisplay.empty() || sessionType == "wayland";
        enforceWayland_ = hostWayland && !isTruthy(explicitXwayland) &&
                          explicitVideo.empty();

        std::string waylandSource;
        if (!hostDisplay.empty()) {
            if (hostDisplay.front() == '/') {
                waylandSource = hostDisplay;
            } else if (!hostXdgRuntimeDir_.empty()) {
                waylandSource = hostXdgRuntimeDir_ + "/" + hostDisplay;
            }
        } else if (!hostXdgRuntimeDir_.empty()) {
            const std::string candidate = hostXdgRuntimeDir_ + "/wayland-0";
            if (isSocket(candidate)) waylandSource = candidate;
        }
        if (isSocket(waylandSource)) {
            waylandSource_ = waylandSource;
            waylandLocalDisplay_ = "wayland-bench";
        } else if (enforceWayland_) {
            return fail(
                "Wayland session detected but no Wayland socket was found "
                "(WAYLAND_DISPLAY='" +
                hostDisplay + "', XDG_RUNTIME_DIR='" + hostXdgRuntimeDir_ +
                "'); refusing to run where SDL could silently fall back to "
                "X11. Set POPTERM_XWAYLAND=1 or SDL_VIDEODRIVER to measure "
                "another driver on purpose.");
        }
        hostWayland_ = hostWayland;

        std::error_code configEc;
        if (!std::filesystem::is_regular_file(opt_.config, configEc) ||
            configEc) {
            return fail("config file not found: " + opt_.config);
        }
        if (::access(opt_.binary.c_str(), X_OK) != 0) {
            return fail("not executable: " + opt_.binary);
        }

        const std::string tmpBase =
            envValue("TMPDIR").empty() ? "/tmp" : envValue("TMPDIR");
        std::string templ = tmpBase;
        if (!templ.empty() && templ.back() != '/') templ.push_back('/');
        templ += "popterm-bench-wake.XXXXXX";
        std::vector<char> buffer(templ.begin(), templ.end());
        buffer.push_back('\0');
        char* created = ::mkdtemp(buffer.data());
        if (created == nullptr) {
            return fail("mkdtemp failed: " + std::string(std::strerror(errno)));
        }
        workDir_ = created;
        configCopy_ = workDir_ + "/config.toml";

        std::ifstream input(opt_.config, std::ios::binary);
        if (!input) return fail("cannot read " + opt_.config);
        std::ostringstream contents;
        contents << input.rdbuf();
        std::string text = contents.str();
        if (opt_.fastPrompt) text = rewriteFastPrompt(text);
        std::ofstream output(configCopy_, std::ios::binary | std::ios::trunc);
        if (!output || !(output << text)) {
            return fail("cannot write " + configCopy_);
        }
        output.close();

        if (!waylandLocalDisplay_.empty()) {
            const std::string link = workDir_ + "/" + waylandLocalDisplay_;
            if (::symlink(waylandSource_.c_str(), link.c_str()) != 0) {
                return fail("cannot link Wayland socket into " + workDir_ +
                            ": " + std::strerror(errno));
            }
        }
        socketPath_ = workDir_ + "/popterm-" +
                      std::to_string(static_cast<long long>(::getuid())) +
                      ".sock";

        if (!opt_.keepLogs.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(opt_.keepLogs, ec);
            if (ec) {
                return fail("cannot create --keep-logs directory: " +
                            opt_.keepLogs);
            }
            keepLogPath_ = opt_.keepLogs + "/popterm.log";
            logCopy_.open(keepLogPath_, std::ios::trunc);
            if (!logCopy_) {
                return fail("cannot write " + keepLogPath_);
            }
        }

        std::printf("popterm wake benchmark\n");
        std::printf("binary: %s\n", opt_.binary.c_str());
        if (opt_.fastPrompt) {
            std::printf("config: %s (copied, shell = /bin/sh)\n",
                        opt_.config.c_str());
        } else {
            std::printf("config: %s (copied)\n", opt_.config.c_str());
        }
        if (!waylandSource_.empty()) {
            std::printf(
                "wayland: socket %s (linked as %s in the isolated runtime "
                "dir)\n",
                waylandSource_.c_str(), waylandLocalDisplay_.c_str());
        } else if (!hostWayland_) {
            std::printf("wayland: not a Wayland session\n");
        }
        if (enforceWayland_) {
            std::printf(
                "video driver: requiring wayland (silent X11 fallback fails "
                "the run)\n");
        }
        std::printf("runs:   %d measured + %d warmup\n\n", opt_.runs,
                    opt_.warmup);
        return true;
    }

    static bool isSocket(const std::string& path) {
        if (path.empty()) return false;
        struct stat st {};
        return ::stat(path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode);
    }

    bool startDaemon() {
        int pipeFds[2] = {-1, -1};
        if (::pipe(pipeFds) != 0) {
            return fail("pipe failed: " + std::string(std::strerror(errno)));
        }
        const pid_t pid = ::fork();
        if (pid < 0) {
            ::close(pipeFds[0]);
            ::close(pipeFds[1]);
            return fail("fork failed: " + std::string(std::strerror(errno)));
        }
        if (pid == 0) {
            ::close(pipeFds[0]);
            (void)::dup2(pipeFds[1], STDERR_FILENO);
            if (pipeFds[1] != STDERR_FILENO) ::close(pipeFds[1]);
            const int devnull = ::open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                (void)::dup2(devnull, STDIN_FILENO);
                (void)::dup2(devnull, STDOUT_FILENO);
                if (devnull > STDERR_FILENO) ::close(devnull);
            }
            (void)::setenv("TMPDIR", workDir_.c_str(), 1);
            (void)::setenv("XDG_RUNTIME_DIR", workDir_.c_str(), 1);
            if (!waylandLocalDisplay_.empty()) {
                (void)::setenv("WAYLAND_DISPLAY",
                               waylandLocalDisplay_.c_str(), 1);
            } else {
                (void)::unsetenv("WAYLAND_DISPLAY");
            }
            (void)::unsetenv("POPTERM_LOG");
            (void)::unsetenv("POPTERM_CONFIG");
            (void)::setenv("POPTERM_BENCH", "1", 1);
            (void)::setenv("POPTERM_LOG_FILE", "none", 1);
            ::execl(opt_.binary.c_str(), opt_.binary.c_str(), "--config",
                    configCopy_.c_str(), "--log-level", "3",
                    static_cast<char*>(nullptr));
            std::perror("exec popterm");
            ::_exit(127);
        }

        ::close(pipeFds[1]);
        logFd_ = pipeFds[0];
        const int flags = ::fcntl(logFd_, F_GETFL, 0);
        if (flags >= 0) {
            (void)::fcntl(logFd_, F_SETFL, flags | O_NONBLOCK);
        }
        const int fdFlags = ::fcntl(logFd_, F_GETFD, 0);
        if (fdFlags >= 0) {
            (void)::fcntl(logFd_, F_SETFD, fdFlags | FD_CLOEXEC);
        }
        daemonPid_ = pid;
        return true;
    }

    bool pollLog(int timeoutMs) {
        if (logFd_ < 0) return false;
        struct pollfd pfd {
            logFd_, POLLIN, 0
        };
        const int ready = ::poll(&pfd, 1, timeoutMs);
        if (ready < 0) {
            if (errno == EINTR) return true;
            return fail("poll on daemon log failed: " +
                        std::string(std::strerror(errno)));
        }
        if (ready > 0) readAvailable();
        return true;
    }

    void readAvailable() {
        char buffer[8192];
        for (;;) {
            const ssize_t n = ::read(logFd_, buffer, sizeof(buffer));
            if (n > 0) {
                partial_.append(buffer, static_cast<size_t>(n));
                size_t newline = 0;
                while ((newline = partial_.find('\n')) != std::string::npos) {
                    std::string line = partial_.substr(0, newline);
                    partial_.erase(0, newline + 1);
                    if (!line.empty() && line.back() == '\r') {
                        line.pop_back();
                    }
                    recordLine(std::move(line));
                }
                continue;
            }
            if (n == 0) {
                logEof_ = true;
                if (!partial_.empty()) {
                    recordLine(std::move(partial_));
                    partial_.clear();
                }
                break;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            break;
        }
    }

    void recordLine(std::string line) {
        const int64_t seen = nowNs();
        if (logCopy_) {
            logCopy_ << line << '\n';
        }
        constexpr std::string_view kVDriver = "video: driver ";
        if (const size_t pos = line.find(kVDriver); pos != std::string::npos) {
            driver_ = trim(line.substr(pos + kVDriver.size()));
        }
        constexpr std::string_view kRenderer = "renderer: ";
        if (const size_t pos = line.find(kRenderer);
            pos != std::string::npos) {
            renderer_ = trim(line.substr(pos + kRenderer.size()));
        }
        events_.push_back(LogEvent{std::move(line), seen});
    }

    bool waitLine(size_t mark,
                  const std::function<bool(const std::string&)>& predicate,
                  const char* what, LogEvent* out) {
        const int64_t deadline =
            nowNs() + static_cast<int64_t>(opt_.timeoutSec) * 1000000000LL;
        for (;;) {
            for (size_t i = mark; i < events_.size(); ++i) {
                if (predicate(events_[i].text)) {
                    if (out) *out = events_[i];
                    return true;
                }
            }
            if (logEof_) {
                return fail(std::string("daemon log closed while waiting for ") +
                            what);
            }
            const int64_t remaining = deadline - nowNs();
            if (remaining <= 0) {
                return fail(std::string("timed out waiting for ") + what);
            }
            const int waitMs = static_cast<int>(
                std::min<int64_t>((remaining + 999999) / 1000000, 1000));
            if (!pollLog(waitMs)) return false;
        }
    }

    static bool lineIsShowFrame(const std::string& line) {
        return line.find("bench: show -> first frame ") != std::string::npos;
    }

    static bool lineIsFullyVisible(const std::string& line) {
        return line.find("bench: show -> fully visible ") != std::string::npos;
    }

    static bool lineIsHidden(const std::string& line) {
        return line.find("] window: hidden") != std::string::npos;
    }

    bool waitForStartup() {
        if (!waitLine(0,
                      [](const std::string& line) {
                          return line.find("ipc: listening on ") !=
                                 std::string::npos;
                      },
                      "ipc listener", nullptr)) {
            return false;
        }
        if (!waitLine(0,
                      [](const std::string& line) {
                          return line.find("bench: shell prompt ") !=
                                 std::string::npos;
                      },
                      "shell prompt", nullptr)) {
            return false;
        }
        if (driver_.empty()) {
            return fail("daemon did not log its SDL video driver");
        }
        if (enforceWayland_ && driver_ != "wayland") {
            return fail("Wayland session selected SDL driver '" + driver_ +
                        "' (silent X11 fallback refused)");
        }
        // Let the first idle turn finish its deferred work (tray setup).
        return sleepDrain(300);
    }

    bool sleepDrain(int64_t durationNs) {
        if (durationNs <= 0) return true;
        const int64_t deadline = nowNs() + durationNs;
        for (;;) {
            const int64_t remaining = deadline - nowNs();
            if (remaining <= 0) return true;
            const int waitMs = static_cast<int>(
                std::min<int64_t>((remaining + 999999) / 1000000, 1000));
            if (!pollLog(waitMs)) return false;
        }
    }

    bool socketCommand(const std::string& command, int64_t* ackNs) {
        sockaddr_un addr {};
        if (!fillSockAddr(socketPath_, &addr)) {
            return fail("invalid socket path: " + socketPath_);
        }
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) {
            return fail("socket failed: " + std::string(std::strerror(errno)));
        }
        if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr),
                      sizeof(addr)) != 0) {
            const int e = errno;
            ::close(fd);
            return fail("connect failed: " + std::string(std::strerror(e)));
        }
        const std::string line = command + "\n";
        if (!sendAll(fd, line)) {
            const int e = errno;
            ::close(fd);
            return fail("send failed: " + std::string(std::strerror(e)));
        }
        struct pollfd pfd {
            fd, POLLIN, 0
        };
        const int ready = ::poll(&pfd, 1, opt_.timeoutSec * 1000);
        if (ready <= 0) {
            ::close(fd);
            return fail("command '" + command + "' timed out waiting for ack");
        }
        char reply[16] = {};
        const ssize_t n = ::recv(fd, reply, sizeof(reply), 0);
        if (n <= 0 ||
            !std::string_view(reply, static_cast<size_t>(n)).starts_with(
                "ok")) {
            ::close(fd);
            return fail("command '" + command + "' was not acknowledged");
        }
        if (ackNs) *ackNs = nowNs();
        ::close(fd);
        return true;
    }

    bool reapClient(pid_t pid, int timeoutMs, std::string* err) {
        const int64_t deadline =
            nowNs() + static_cast<int64_t>(timeoutMs) * 1000000;
        for (;;) {
            int status = 0;
            const pid_t done = ::waitpid(pid, &status, WNOHANG);
            if (done == pid) {
                if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                    *err = "popterm --show exited with status " +
                           std::to_string(WIFEXITED(status)
                                              ? WEXITSTATUS(status)
                                              : -1);
                    return false;
                }
                return true;
            }
            if (done < 0 && errno != EINTR) {
                const int e = errno;
                if (e != ECHILD) {
                    (void)::kill(pid, SIGKILL);
                    int status = 0;
                    (void)::waitpid(pid, &status, 0);
                }
                *err = "waitpid(popterm --show): " +
                       std::string(std::strerror(e));
                return false;
            }
            if (nowNs() >= deadline) {
                (void)::kill(pid, SIGKILL);
                int status = 0;
                (void)::waitpid(pid, &status, 0);
                *err = "timed out waiting for popterm --show to exit";
                return false;
            }
            const int64_t remaining = deadline - nowNs();
            const int waitMs = static_cast<int>(
                std::min<int64_t>((remaining + 999999) / 1000000, 20));
            if (!pollLog(waitMs)) {
                *err = error_;
                return false;
            }
        }
    }

    struct WakeSample {
        double externalMs = 0.0;
        double internalMs = 0.0;
        double overheadMs = 0.0;
        double ackMs = 0.0;
    };

    bool wakeOnce(bool clientMode, WakeSample* sample) {
        // Randomize against the hidden loop's poll phase so one phase is not
        // over-represented in the baseline.
        const uint64_t jitterMs = rng_() % 56;
        if (!sleepDrain(static_cast<int64_t>(jitterMs) * 1000000)) {
            return false;
        }

        const size_t mark = events_.size();
        const int64_t start = nowNs();
        int64_t ackNs = 0;
        LogEvent frameEvent;
        if (clientMode) {
            const pid_t child = ::fork();
            if (child < 0) {
                return fail("fork failed: " +
                            std::string(std::strerror(errno)));
            }
            if (child == 0) {
                (void)::setenv("TMPDIR", workDir_.c_str(), 1);
                (void)::setenv("XDG_RUNTIME_DIR", workDir_.c_str(), 1);
                if (!waylandLocalDisplay_.empty()) {
                    (void)::setenv("WAYLAND_DISPLAY",
                                   waylandLocalDisplay_.c_str(), 1);
                } else {
                    (void)::unsetenv("WAYLAND_DISPLAY");
                }
                (void)::unsetenv("POPTERM_LOG");
                (void)::unsetenv("POPTERM_CONFIG");
                (void)::setenv("POPTERM_LOG_FILE", "none", 1);
                ::execl(opt_.binary.c_str(), opt_.binary.c_str(), "--show",
                        static_cast<char*>(nullptr));
                std::perror("exec popterm --show");
                ::_exit(127);
            }
            if (!waitLine(mark, lineIsShowFrame, "show -> first frame",
                          &frameEvent)) {
                ::kill(child, SIGKILL);
                int status = 0;
                (void)::waitpid(child, &status, 0);
                return false;
            }
            sample->externalMs = nsToMs(frameEvent.seenNs - start);
            std::string reapError;
            if (!reapClient(child, 2000, &reapError)) {
                return fail(reapError);
            }
        } else {
            if (!socketCommand("show", &ackNs)) return false;
            if (!waitLine(mark, lineIsShowFrame, "show -> first frame",
                          &frameEvent)) {
                return false;
            }
            sample->externalMs = nsToMs(frameEvent.seenNs - start);
            sample->ackMs = nsToMs(ackNs - start);
        }

        constexpr std::string_view kMarker = "show -> first frame ";
        const size_t marker = frameEvent.text.find(kMarker);
        const char* number =
            frameEvent.text.c_str() + marker + kMarker.size();
        char* end = nullptr;
        sample->internalMs = std::strtod(number, &end);
        if (end == number) {
            return fail("cannot parse internal show -> first frame timing");
        }
        sample->overheadMs = sample->externalMs - sample->internalMs;

        if (!waitLine(mark, lineIsFullyVisible, "show -> fully visible",
                      nullptr)) {
            return false;
        }
        const size_t hideMark = events_.size();
        if (!socketCommand("hide", nullptr)) return false;
        if (!waitLine(hideMark, lineIsHidden, "window: hidden", nullptr)) {
            return false;
        }
        return true;
    }

    bool measureMode(bool clientMode, const char* label) {
        struct Samples {
            std::vector<double> external;
            std::vector<double> internal;
            std::vector<double> overhead;
            std::vector<double> ack;
        } samples;
        const int total = opt_.warmup + opt_.runs;
        for (int i = 0; i < total; ++i) {
            WakeSample sample;
            if (!wakeOnce(clientMode, &sample)) return false;
            if (i < opt_.warmup) continue;
            samples.external.push_back(sample.externalMs);
            samples.internal.push_back(sample.internalMs);
            samples.overhead.push_back(sample.overheadMs);
            if (!clientMode) samples.ack.push_back(sample.ackMs);
        }
        const std::string prefix = std::string(label) + " ";
        wakeRows_.push_back(
            WakeRow{prefix + "end-to-end", computeStats(samples.external)});
        wakeRows_.push_back(
            WakeRow{prefix + "internal show->frame",
                    computeStats(samples.internal)});
        wakeRows_.push_back(
            WakeRow{prefix + "pre-handler overhead",
                    computeStats(samples.overhead)});
        if (!clientMode) {
            wakeRows_.push_back(
                WakeRow{prefix + "command ack", computeStats(samples.ack)});
        }
        return true;
    }

    bool sampleMemory(const char* label) {
        memoryRows_.push_back(MemRow{label, readMemory(daemonPid_)});
        return true;
    }

    bool openAndSampleSettings() {
        size_t mark = events_.size();
        if (!socketCommand("settings", nullptr)) return false;
        if (!waitLine(mark,
                      [](const std::string& line) {
                          return line.find("settings window opened") !=
                                 std::string::npos;
                      },
                      "settings window opened", nullptr)) {
            return false;
        }
        if (!sleepDrain(350000000LL)) return false;
        if (!sampleMemory("settings open")) return false;

        mark = events_.size();
        if (!socketCommand("hide", nullptr)) return false;
        if (!waitLine(mark, lineIsHidden, "window: hidden (settings close)",
                      nullptr)) {
            return false;
        }
        if (!sleepDrain(100000000LL)) return false;
        if (!sampleMemory("hidden after settings close")) return false;
        return printResults();
    }

    bool printResults() {
        std::printf(
            "wake (ms; end-to-end = client action to daemon log line, "
            "internal = daemon show -> present)\n");
        std::printf("%-42s %8s %8s %8s\n", "metric", "min", "median", "max");
        std::printf(
            "%-42s %8s %8s %8s\n",
            "------------------------------------------", "--------",
            "--------", "--------");
        for (const WakeRow& row : wakeRows_) {
            printStatsRow(row.label.c_str(), row.stats);
        }
        std::printf(
            "\nmemory (resident pid %lld, MiB; Linux /proc VmRSS / "
            "smaps_rollup)\n",
            static_cast<long long>(daemonPid_));
        std::printf("%-32s %8s %8s %10s %13s\n", "checkpoint", "RSS", "PSS",
                    "Anonymous", "Private Dirty");
        std::printf("%-32s %8s %8s %10s %13s\n",
                    "--------------------------------", "--------",
                    "--------", "----------", "-------------");
        for (const MemRow& row : memoryRows_) {
            const std::string rss = formatMem(row.values.rss);
            const std::string pss = formatMem(row.values.pss);
            const std::string anon = formatMem(row.values.anonymous);
            const std::string dirty = formatMem(row.values.privateDirty);
            std::printf("%-32s %8s %8s %10s %13s\n", row.label.c_str(),
                        rss.c_str(), pss.c_str(), anon.c_str(),
                        dirty.c_str());
        }
        std::printf("\n");
        return true;
    }

    struct WakeRow {
        std::string label;
        Stats stats;
    };

    struct MemRow {
        std::string label;
        MemValues values;
    };

    static std::string formatMem(const std::optional<double>& value) {
        if (!value) return "-";
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%.1f", *value);
        return buffer;
    }

    void cleanup() {
        if (logCopy_.is_open()) logCopy_.close();
        if (daemonPid_ > 0) {
            // Ask the resident to quit through the normal IPC command, then
            // fall back to signals if it is stuck during shutdown.
            const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
            if (fd >= 0) {
                sockaddr_un addr {};
                if (fillSockAddr(socketPath_, &addr) &&
                    ::connect(fd, reinterpret_cast<const sockaddr*>(&addr),
                              sizeof(addr)) == 0) {
                    (void)sendAll(fd, "quit\n");
                }
                ::close(fd);
            }
            bool gone = false;
            for (int i = 0; i < 100; ++i) {
                int status = 0;
                const pid_t r = ::waitpid(daemonPid_, &status, WNOHANG);
                if (r == daemonPid_ || (r < 0 && errno == ECHILD)) {
                    gone = true;
                    break;
                }
                ::usleep(10 * 1000);
            }
            if (!gone) {
                (void)::kill(daemonPid_, SIGTERM);
                for (int i = 0; i < 20; ++i) {
                    int status = 0;
                    const pid_t r = ::waitpid(daemonPid_, &status, WNOHANG);
                    if (r == daemonPid_ || (r < 0 && errno == ECHILD)) {
                        gone = true;
                        break;
                    }
                    ::usleep(10 * 1000);
                }
            }
            if (!gone) {
                (void)::kill(daemonPid_, SIGKILL);
                int status = 0;
                (void)::waitpid(daemonPid_, &status, 0);
            }
            daemonPid_ = -1;
        }
        if (logFd_ >= 0) {
            ::close(logFd_);
            logFd_ = -1;
        }
        if (!workDir_.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(workDir_, ec);
            workDir_.clear();
        }
        if (!keepLogPath_.empty()) {
            std::fprintf(stderr, "bench-wake: logs kept in %s\n",
                         keepLogPath_.c_str());
        }
    }

    Options opt_;
    std::string error_;
    std::string workDir_;
    std::string configCopy_;
    std::string socketPath_;
    std::string keepLogPath_;
    std::string hostXdgRuntimeDir_;
    std::string waylandSource_;
    std::string waylandLocalDisplay_;
    bool hostWayland_ = false;
    bool enforceWayland_ = false;
    pid_t daemonPid_ = -1;
    int logFd_ = -1;
    bool logEof_ = false;
    std::string partial_;
    std::deque<LogEvent> events_;
    std::string driver_;
    std::string renderer_;
    std::ofstream logCopy_;
    std::mt19937_64 rng_{1};
    std::vector<WakeRow> wakeRows_;
    std::vector<MemRow> memoryRows_;
};

}  // namespace

int main(int argc, char** argv) {
    Options options;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        auto next = [&](const char* flag) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "bench-wake: %s requires a value\n",
                             flag);
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--binary") {
            options.binary = next("--binary");
        } else if (arg == "--config") {
            options.config = next("--config");
        } else if (arg == "--runs") {
            if (!parsePositiveInt(next("--runs"), &options.runs)) {
                std::fprintf(stderr,
                             "bench-wake: --runs must be a positive integer\n");
                return 2;
            }
        } else if (arg == "--warmup") {
            if (!parseNonNegativeInt(next("--warmup"), &options.warmup)) {
                std::fprintf(
                    stderr,
                    "bench-wake: --warmup must be a non-negative integer\n");
                return 2;
            }
        } else if (arg == "--timeout") {
            if (!parsePositiveInt(next("--timeout"), &options.timeoutSec)) {
                std::fprintf(
                    stderr,
                    "bench-wake: --timeout must be a positive integer\n");
                return 2;
            }
        } else if (arg == "--keep-logs") {
            options.keepLogs = next("--keep-logs");
        } else if (arg == "--fast-prompt") {
            options.fastPrompt = true;
        } else if (arg == "--help" || arg == "-h") {
            printUsage();
            return 0;
        } else {
            std::fprintf(stderr,
                         "bench-wake: unknown argument: %.*s (try --help)\n",
                         static_cast<int>(arg.size()), arg.data());
            return 2;
        }
    }

    if (options.binary.empty()) options.binary = defaultBinaryPath(argv[0]);
    if (options.config.empty()) {
        options.config =
            std::string(POPTERM_BENCH_SOURCE_DIR) + "/examples/config.toml";
    }
    if (options.binary.empty()) {
        std::fprintf(stderr,
                     "bench-wake: cannot locate popterm; pass --binary\n");
        return 2;
    }

    Benchmark benchmark(std::move(options));
    if (!benchmark.run()) {
        benchmark.printDiagnostics();
        return 1;
    }
    return 0;
}
