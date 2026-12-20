// End-to-end wake and resident-memory benchmark.
//
// Starts a hidden resident instance in an isolated runtime directory (with the
// host Wayland socket linked in when present), then measures two ways to wake
// it: the `popterm --show` client and a raw `show` command on the Unix socket.
// Both report the end-to-end time from the client action to the daemon's
// `bench: show -> first frame` log line plus the daemon's internal
// `show -> first frame` stage, so IPC and event-loop overhead stay visible.
// It also samples RSS/PSS/Anonymous/Private Dirty at hidden and post-operation
// checkpoints on Linux, and on Linux reports the resident CPU time consumed
// from the show request until the reveal animation finishes.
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
#include <expected>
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

#include "core/Result.h"
#include "core/UniqueFd.h"

#ifndef POPTERM_BENCH_SOURCE_DIR
#define POPTERM_BENCH_SOURCE_DIR "."
#endif

namespace {

using Clock = std::chrono::steady_clock;
using pt::Error;
using pt::Result;
using pt::UniqueFd;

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
    bool heavyOutput = false;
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
        "  --heavy-output    run a benchmark shell that emits heavy output on\n"
        "                    request, then sample hidden peak/reclaim and\n"
        "                    clearing scrollback through a config reload\n"
        "  --runs <n>        measured wake cycles per mode (default: 10)\n"
        "  --warmup <n>      discarded cycles per mode (default: 2)\n"
        "  --timeout <sec>   per-wait timeout (default: 10)\n"
        "  --keep-logs <dir> keep the daemon log in <dir>/popterm.log\n"
        "  -h, --help        show this help\n"
        "\n"
        "The resident process is sampled at hidden startup, after show/hide,\n"
        "while settings are open, after the first settings close and after\n"
        "three repeated open/close cycles, and after a 2 s hidden idle dwell\n"
        "(the deep idle reclaim revisit). With --heavy-output it also samples\n"
        "a hidden heavy-output peak, the post-burst reclaim, and clearing\n"
        "scrollback via config reload. On Linux the memory columns come from\n"
        "/proc/<pid>/status and smaps_rollup, and animation CPU is the sum of\n"
        "the resident threads' schedstat run time between show and fully\n"
        "visible; the resident pid is sampled, not its shell child.\n");
}

Result<int> parseIntOption(const char* text, int minValue, int maxValue) {
    if (!text || *text == '\0') return pt::fail("expected an integer");
    char* end = nullptr;
    errno = 0;
    const long value = std::strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value < minValue ||
        value > maxValue) {
        return pt::fail(std::string("expected an integer between ") +
                        std::to_string(minValue) + " and " +
                        std::to_string(maxValue));
    }
    return static_cast<int>(value);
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

std::string rewriteShell(const std::string& text,
                         const std::string& shell) {
    std::istringstream in(text);
    std::ostringstream out;
    std::string line;
    bool inTerm = false;
    bool done = false;
    while (std::getline(in, line)) {
        const std::string trimmed = trim(line);
        if (!trimmed.empty() && trimmed.front() == '[') {
            if (inTerm && !done) {
                out << "shell = \"" << shell << "\"\n";
                done = true;
            }
            inTerm = trimmed == "[term]";
        } else if (inTerm && !done) {
            const size_t equals = trimmed.find('=');
            if (equals != std::string::npos &&
                trim(trimmed.substr(0, equals)) == "shell") {
                out << "shell = \"" << shell << "\"\n";
                done = true;
                continue;
            }
        }
        out << line << '\n';
    }
    if (!done) {
        if (!inTerm) out << "\n[term]\n";
        out << "shell = \"" << shell << "\"\n";
    }
    return out.str();
}

std::string rewriteFastPrompt(const std::string& text) {
    return rewriteShell(text, "/bin/sh");
}

std::string rewriteTermKey(const std::string& text, const std::string& key,
                           const std::string& value) {
    std::istringstream in(text);
    std::ostringstream out;
    std::string line;
    bool inTerm = false;
    bool done = false;
    while (std::getline(in, line)) {
        const std::string trimmed = trim(line);
        if (!trimmed.empty() && trimmed.front() == '[') {
            if (inTerm && !done) {
                out << key << " = " << value << '\n';
                done = true;
            }
            inTerm = trimmed == "[term]";
        } else if (inTerm && !done) {
            const size_t equals = trimmed.find('=');
            if (equals != std::string::npos &&
                trim(trimmed.substr(0, equals)) == key) {
                out << key << " = " << value << '\n';
                done = true;
                continue;
            }
        }
        out << line << '\n';
    }
    if (!done) {
        if (!inTerm) out << "\n[term]\n";
        out << key << " = " << value << '\n';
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

std::optional<double> readProcKb(const std::string& path, const char* key) {
    std::ifstream in(path);
    if (!in) return std::nullopt;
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
        return value / 1024.0;
    }
    return std::nullopt;
}

MemValues readMemory(pid_t pid) {
    MemValues values;
#if defined(__linux__)
    const std::string base = "/proc/" + std::to_string(pid);
    values.rss = readProcKb(base + "/status", "VmRSS:");
    const std::optional<double> anonStatus =
        readProcKb(base + "/status", "RssAnon:");
    values.pss = readProcKb(base + "/smaps_rollup", "Pss:");
    values.anonymous = readProcKb(base + "/smaps_rollup", "Anonymous:");
    if (!values.anonymous) values.anonymous = anonStatus;
    values.privateDirty =
        readProcKb(base + "/smaps_rollup", "Private_Dirty:");
#else
    (void)pid;
#endif
    return values;
}

// Sum of every thread's CPU time (nanoseconds from schedstat) in the resident
// process, converted to milliseconds. Used to compare the animation's own
// rendering cost without wall-clock sleeps dominating the number.
std::optional<double> readProcessCpuMs(pid_t pid) {
#if defined(__linux__)
    const std::filesystem::path taskDir =
        "/proc/" + std::to_string(pid) + "/task";
    std::error_code ec;
    std::filesystem::directory_iterator it(taskDir, ec);
    if (ec) return std::nullopt;
    const std::filesystem::directory_iterator end;
    double totalNs = 0.0;
    for (; it != end; it.increment(ec)) {
        if (ec) break;
        std::ifstream in(it->path() / "schedstat");
        unsigned long long runNs = 0;
        if (in >> runNs) totalNs += static_cast<double>(runNs);
    }
    if (ec || totalNs <= 0.0) return std::nullopt;
    return totalNs / 1e6;
#else
    (void)pid;
    return std::nullopt;
#endif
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

std::string formatMem(const std::optional<double>& value) {
    if (!value) return "-";
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.1f", *value);
    return buffer;
}

struct WakeSample {
    double externalMs = 0.0;
    double internalMs = 0.0;
    double overheadMs = 0.0;
    double ackMs = 0.0;
    std::optional<double> animationCpuMs;
};

enum class WakeMode { ClientShow, RawIpcShow };

class Benchmark {
public:
    explicit Benchmark(Options options) : opt_(std::move(options)) {}
    ~Benchmark() { cleanup(); }

    Benchmark(const Benchmark&) = delete;
    Benchmark& operator=(const Benchmark&) = delete;

    Result<void> run() {
        if (auto prepared = prepare(); !prepared) return prepared;
        if (auto started = startDaemon(); !started) return started;
        if (auto ready = waitForStartup(); !ready) return ready;
        std::printf("video driver: %s\n", driver_.c_str());
        if (!renderer_.empty()) {
            std::printf("renderer: %s\n", renderer_.c_str());
        }
        std::printf("\n");

        memoryRows_.push_back(MemRow{"hidden startup", readMemory(daemonPid_)});
        if (auto client = measureMode(WakeMode::ClientShow, "client --show");
            !client) {
            return client;
        }
        if (auto raw = measureMode(WakeMode::RawIpcShow, "raw IPC show");
            !raw) {
            return raw;
        }

        if (auto pumped = pumpLogFor(150000000LL); !pumped) return pumped;
        memoryRows_.push_back(
            MemRow{"hidden after show/hide", readMemory(daemonPid_)});
        return openAndSampleSettings();
    }

    void printDiagnostics(const Error& error) const {
        std::fprintf(stderr, "bench-wake: %s\n", error.message.c_str());
        const size_t first = events_.size() > 20 ? events_.size() - 20 : 0;
        for (size_t i = first; i < events_.size(); ++i) {
            std::fprintf(stderr, "%s\n", events_[i].text.c_str());
        }
    }

private:
    Result<void> prepare() {
        // Match the host's Wayland setup before replacing XDG_RUNTIME_DIR for
        // the isolated instance.
        hostXdgRuntimeDir_ = envValue("XDG_RUNTIME_DIR");
        const std::string hostDisplay = envValue("WAYLAND_DISPLAY");
        const std::string sessionType = envValue("XDG_SESSION_TYPE");
        std::string explicitVideo = envValue("SDL_VIDEO_DRIVER");
        if (explicitVideo.empty()) explicitVideo = envValue("SDL_VIDEODRIVER");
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
            return pt::fail(
                "Wayland session detected but no Wayland socket was found "
                "(WAYLAND_DISPLAY='" +
                hostDisplay + "', XDG_RUNTIME_DIR='" + hostXdgRuntimeDir_ +
                "'); refusing to run where SDL could silently fall back to "
                "X11. Set POPTERM_XWAYLAND=1 or SDL_VIDEO_DRIVER to measure "
                "another driver on purpose.");
        }
        hostWayland_ = hostWayland;

        std::error_code configEc;
        if (!std::filesystem::is_regular_file(opt_.config, configEc) ||
            configEc) {
            return pt::fail("config file not found: " + opt_.config);
        }
        if (::access(opt_.binary.c_str(), X_OK) != 0) {
            return pt::fail("not executable: " + opt_.binary);
        }

        const std::string tmpEnv = envValue("TMPDIR");
        const std::string tmpBase = tmpEnv.empty() ? "/tmp" : tmpEnv;
        std::string templ = tmpBase;
        if (!templ.empty() && templ.back() != '/') templ.push_back('/');
        templ += "popterm-bench-wake.XXXXXX";
        std::vector<char> buffer(templ.begin(), templ.end());
        buffer.push_back('\0');
        char* created = ::mkdtemp(buffer.data());
        if (created == nullptr) {
            const int e = errno;
            return pt::fail("mkdtemp failed: " + std::string(std::strerror(e)),
                            e);
        }
        workDir_ = created;
        configCopy_ = workDir_ + "/config.toml";

        std::string benchShell;
        if (opt_.heavyOutput) {
            benchShell = workDir_ + "/bench-shell.sh";
            std::ofstream script(benchShell,
                                 std::ios::binary | std::ios::trunc);
            script << "#!/bin/sh\n"
                      "printf 'ready\\n'\n"
                      "dir='"
                   << workDir_
                   << "'\n"
                      "while :; do\n"
                      "  if [ -f \"$dir/emit\" ]; then\n"
                      "    rm -f \"$dir/emit\"\n"
                      "    awk 'BEGIN { for (i = 0; i < 48000; ++i) "
                      "printf \"bench-output-%05d %075d\\n\", i, i }'\n"
                      "    : > \"$dir/emitted\"\n"
                      "  fi\n"
                      "  sleep 0.02\n"
                      "done\n";
            script.close();
            if (!script || ::chmod(benchShell.c_str(), 0700) != 0) {
                return pt::fail("cannot create benchmark shell script: " +
                                benchShell);
            }
        }

        std::ifstream input(opt_.config, std::ios::binary);
        if (!input) return pt::fail("cannot read " + opt_.config);
        std::ostringstream contents;
        contents << input.rdbuf();
        std::string text = contents.str();
        if (opt_.heavyOutput) {
            text = rewriteShell(text, benchShell);
        } else if (opt_.fastPrompt) {
            text = rewriteFastPrompt(text);
        }
        std::ofstream output(configCopy_, std::ios::binary | std::ios::trunc);
        if (!output || !(output << text)) {
            return pt::fail("cannot write " + configCopy_);
        }
        output.close();
        configText_ = text;

        if (!waylandLocalDisplay_.empty()) {
            const std::string link = workDir_ + "/" + waylandLocalDisplay_;
            if (::symlink(waylandSource_.c_str(), link.c_str()) != 0) {
                const int e = errno;
                return pt::fail("cannot link Wayland socket into " + workDir_ +
                                    ": " + std::strerror(e),
                                e);
            }
        }
        socketPath_ = workDir_ + "/popterm-" +
                      std::to_string(static_cast<long long>(::getuid())) +
                      ".sock";

        if (!opt_.keepLogs.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(opt_.keepLogs, ec);
            if (ec) {
                return pt::fail("cannot create --keep-logs directory: " +
                                opt_.keepLogs);
            }
            keepLogPath_ = opt_.keepLogs + "/popterm.log";
            logCopy_.open(keepLogPath_, std::ios::trunc);
            if (!logCopy_) {
                return pt::fail("cannot write " + keepLogPath_);
            }
        }

        std::printf("popterm wake benchmark\n");
        std::printf("binary: %s\n", opt_.binary.c_str());
        if (opt_.heavyOutput) {
            std::printf("config: %s (copied, heavy-output benchmark shell)\n",
                        opt_.config.c_str());
        } else if (opt_.fastPrompt) {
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
        return {};
    }

    static bool isSocket(const std::string& path) {
        if (path.empty()) return false;
        struct stat st {};
        return ::stat(path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode);
    }

    Result<void> startDaemon() {
        int pipeFds[2] = {-1, -1};
        if (::pipe(pipeFds) != 0) {
            const int e = errno;
            return pt::fail("pipe failed: " + std::string(std::strerror(e)), e);
        }
        UniqueFd readEnd(pipeFds[0]);
        UniqueFd writeEnd(pipeFds[1]);
        const pid_t pid = ::fork();
        if (pid < 0) {
            const int e = errno;
            return pt::fail("fork failed: " + std::string(std::strerror(e)), e);
        }
        if (pid == 0) {
            readEnd.reset();
            const int pipeWrite = writeEnd.release();
            if (::dup2(pipeWrite, STDERR_FILENO) < 0) ::_exit(127);
            if (pipeWrite != STDERR_FILENO) {
                UniqueFd closer(pipeWrite);
                (void)closer;
            }
            UniqueFd devnull(::open("/dev/null", O_RDWR));
            if (devnull) {
                (void)::dup2(devnull.get(), STDIN_FILENO);
                (void)::dup2(devnull.get(), STDOUT_FILENO);
            }
            devnull.reset();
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
                    configCopy_.c_str(), "--log-level", "2",
                    static_cast<char*>(nullptr));
            std::perror("exec popterm");
            ::_exit(127);
        }

        writeEnd.reset();
        logFd_ = std::move(readEnd);
        const int flags = ::fcntl(logFd_.get(), F_GETFL, 0);
        if (flags >= 0) {
            (void)::fcntl(logFd_.get(), F_SETFL, flags | O_NONBLOCK);
        }
        const int fdFlags = ::fcntl(logFd_.get(), F_GETFD, 0);
        if (fdFlags >= 0) {
            (void)::fcntl(logFd_.get(), F_SETFD, fdFlags | FD_CLOEXEC);
        }
        daemonPid_ = pid;
        return {};
    }

    Result<void> pollLog(int timeoutMs) {
        if (!logFd_) return pt::fail("daemon log is closed");
        struct pollfd pfd {
            logFd_.get(), POLLIN, 0
        };
        const int ready = ::poll(&pfd, 1, timeoutMs);
        if (ready < 0) {
            if (errno == EINTR) return {};
            const int e = errno;
            return pt::fail("poll on daemon log failed: " +
                                std::string(std::strerror(e)),
                            e);
        }
        if (ready > 0) readAvailable();
        return {};
    }

    void readAvailable() {
        char buffer[8192];
        for (;;) {
            const ssize_t n = ::read(logFd_.get(), buffer, sizeof(buffer));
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
            logEof_ = true;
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

    Result<LogEvent> waitForLine(
        size_t mark, const std::function<bool(const std::string&)>& predicate,
        const char* what) {
        const int64_t deadline =
            nowNs() + static_cast<int64_t>(opt_.timeoutSec) * 1000000000LL;
        for (;;) {
            for (size_t i = mark; i < events_.size(); ++i) {
                if (predicate(events_[i].text)) return events_[i];
            }
            if (logEof_) {
                return pt::fail(std::string(
                                    "daemon log closed while waiting for ") +
                                what);
            }
            const int64_t remaining = deadline - nowNs();
            if (remaining <= 0) {
                return pt::fail(std::string("timed out waiting for ") + what);
            }
            const int waitMs = static_cast<int>(
                std::min<int64_t>((remaining + 999999) / 1000000, 1000));
            if (auto pumped = pollLog(waitMs); !pumped) {
                return std::unexpected(std::move(pumped.error()));
            }
        }
    }

    static bool lineIsShowFrame(const std::string& line) {
        return line.find("bench: show -> first frame ") != std::string::npos;
    }

    static bool lineIsFullyVisible(const std::string& line) {
        return line.find("bench: show -> fully visible ") != std::string::npos;
    }

    static bool lineIsHidden(const std::string& line) {
        return line.find("bench: window hidden") != std::string::npos;
    }

    Result<void> waitForStartup() {
        auto listener = waitForLine(
            0,
            [](const std::string& line) {
                return line.find("ipc: listening on ") != std::string::npos;
            },
            "ipc listener");
        if (!listener) return std::unexpected(std::move(listener.error()));
        auto prompt = waitForLine(
            0,
            [](const std::string& line) {
                return line.find("bench: shell prompt ") != std::string::npos;
            },
            "shell prompt");
        if (!prompt) return std::unexpected(std::move(prompt.error()));
        if (driver_.empty()) {
            return pt::fail("daemon did not log its SDL video driver");
        }
        if (enforceWayland_ && driver_ != "wayland") {
            return pt::fail("Wayland session selected SDL driver '" + driver_ +
                            "' (silent X11 fallback refused)");
        }
        // Let the first idle turn finish its deferred work (tray setup).
        return pumpLogFor(300000000LL);
    }

    Result<void> pumpLogFor(int64_t durationNs) {
        if (durationNs <= 0) return {};
        const int64_t deadline = nowNs() + durationNs;
        for (;;) {
            const int64_t remaining = deadline - nowNs();
            if (remaining <= 0) return {};
            const int waitMs = static_cast<int>(
                std::min<int64_t>((remaining + 999999) / 1000000, 1000));
            if (auto pumped = pollLog(waitMs); !pumped) return pumped;
        }
    }

    Result<int64_t> socketCommand(const std::string& command) {
        sockaddr_un addr {};
        if (!fillSockAddr(socketPath_, &addr)) {
            return pt::fail("invalid socket path: " + socketPath_);
        }
        UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM, 0));
        if (!fd) {
            const int e = errno;
            return pt::fail("socket failed: " + std::string(std::strerror(e)),
                            e);
        }
        if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&addr),
                      sizeof(addr)) != 0) {
            const int e = errno;
            return pt::fail("connect failed: " + std::string(std::strerror(e)),
                            e);
        }
        const std::string line = command + "\n";
        if (!sendAll(fd.get(), line)) {
            const int e = errno;
            return pt::fail("send failed: " + std::string(std::strerror(e)), e);
        }
        struct pollfd pfd {
            fd.get(), POLLIN, 0
        };
        const int ready = ::poll(&pfd, 1, opt_.timeoutSec * 1000);
        if (ready <= 0) {
            if (ready < 0) {
                const int e = errno;
                return pt::fail("poll on ipc reply failed: " +
                                    std::string(std::strerror(e)),
                                e);
            }
            return pt::fail("command '" + command +
                            "' timed out waiting for its ok reply");
        }
        char reply[16] = {};
        const ssize_t n = ::recv(fd.get(), reply, sizeof(reply), 0);
        if (n <= 0 ||
            !std::string_view(reply, static_cast<size_t>(n)).starts_with(
                "ok")) {
            return pt::fail("command '" + command + "' was not acknowledged");
        }
        return nowNs();
    }

    Result<void> reapClient(pid_t pid, int timeoutMs) {
        const int64_t deadline =
            nowNs() + static_cast<int64_t>(timeoutMs) * 1000000;
        for (;;) {
            int status = 0;
            const pid_t done = ::waitpid(pid, &status, WNOHANG);
            if (done == pid) {
                if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                    return pt::fail(
                        "popterm --show exited with status " +
                        std::to_string(WIFEXITED(status) ? WEXITSTATUS(status)
                                                         : -1));
                }
                return {};
            }
            if (done < 0 && errno != EINTR) {
                const int e = errno;
                if (e != ECHILD) {
                    (void)::kill(pid, SIGKILL);
                    int reapedStatus = 0;
                    (void)::waitpid(pid, &reapedStatus, 0);
                }
                return pt::fail("waitpid(popterm --show): " +
                                    std::string(std::strerror(e)),
                                e);
            }
            if (nowNs() >= deadline) {
                (void)::kill(pid, SIGKILL);
                int reapedStatus = 0;
                (void)::waitpid(pid, &reapedStatus, 0);
                return pt::fail("timed out waiting for popterm --show to exit");
            }
            const int64_t remaining = deadline - nowNs();
            const int waitMs = static_cast<int>(
                std::min<int64_t>((remaining + 999999) / 1000000, 20));
            if (auto pumped = pollLog(waitMs); !pumped) {
                (void)::kill(pid, SIGKILL);
                int reapedStatus = 0;
                (void)::waitpid(pid, &reapedStatus, 0);
                return pumped;
            }
        }
    }

    Result<WakeSample> wakeOnce(WakeMode mode) {
        // Vary the delay before each wake to spread OS scheduling; kept from
        // the polling-era baseline so results stay comparable.
        const uint64_t jitterMs = rng_() % 56;
        if (auto pumped = pumpLogFor(static_cast<int64_t>(jitterMs) * 1000000);
            !pumped) {
            return std::unexpected(std::move(pumped.error()));
        }

        const size_t mark = events_.size();
        const int64_t start = nowNs();
        const std::optional<double> cpuBefore = readProcessCpuMs(daemonPid_);
        WakeSample sample;
        LogEvent frameEvent;
        if (mode == WakeMode::ClientShow) {
            const pid_t child = ::fork();
            if (child < 0) {
                const int e = errno;
                return pt::fail("fork failed: " +
                                    std::string(std::strerror(e)),
                                e);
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
            auto frame = waitForLine(mark, lineIsShowFrame,
                                     "show -> first frame");
            if (!frame) {
                (void)::kill(child, SIGKILL);
                int status = 0;
                (void)::waitpid(child, &status, 0);
                return std::unexpected(std::move(frame.error()));
            }
            frameEvent = *frame;
            sample.externalMs = nsToMs(frameEvent.seenNs - start);
            if (auto reaped = reapClient(child, 2000); !reaped) {
                return std::unexpected(std::move(reaped.error()));
            }
        } else {
            auto acked = socketCommand("show");
            if (!acked) return std::unexpected(std::move(acked.error()));
            auto frame = waitForLine(mark, lineIsShowFrame,
                                     "show -> first frame");
            if (!frame) return std::unexpected(std::move(frame.error()));
            frameEvent = *frame;
            sample.externalMs = nsToMs(frameEvent.seenNs - start);
            sample.ackMs = nsToMs(*acked - start);
        }

        constexpr std::string_view kMarker = "show -> first frame ";
        const size_t marker = frameEvent.text.find(kMarker);
        if (marker == std::string::npos) {
            return pt::fail("show -> first frame line has no timing value");
        }
        const char* number = frameEvent.text.c_str() + marker + kMarker.size();
        char* end = nullptr;
        sample.internalMs = std::strtod(number, &end);
        if (end == number) {
            return pt::fail("cannot parse internal show -> first frame timing");
        }
        sample.overheadMs = sample.externalMs - sample.internalMs;

        if (auto visible =
                waitForLine(mark, lineIsFullyVisible, "show -> fully visible");
            !visible) {
            return std::unexpected(std::move(visible.error()));
        }
        if (cpuBefore) {
            if (const std::optional<double> cpuAfter =
                    readProcessCpuMs(daemonPid_);
                cpuAfter && *cpuAfter >= *cpuBefore) {
                sample.animationCpuMs = *cpuAfter - *cpuBefore;
            }
        }
        const size_t hideMark = events_.size();
        if (auto hiddenCommand = socketCommand("hide"); !hiddenCommand) {
            return std::unexpected(std::move(hiddenCommand.error()));
        }
        if (auto hidden =
                waitForLine(hideMark, lineIsHidden, "window: hidden");
            !hidden) {
            return std::unexpected(std::move(hidden.error()));
        }
        return sample;
    }

    Result<void> measureMode(WakeMode mode, const char* label) {
        struct Samples {
            std::vector<double> external;
            std::vector<double> internal;
            std::vector<double> overhead;
            std::vector<double> ack;
            std::vector<double> animationCpu;
        } samples;
        const bool recordAck = mode == WakeMode::RawIpcShow;
        const int total = opt_.warmup + opt_.runs;
        for (int i = 0; i < total; ++i) {
            auto sample = wakeOnce(mode);
            if (!sample) return std::unexpected(std::move(sample.error()));
            if (i < opt_.warmup) continue;
            samples.external.push_back(sample->externalMs);
            samples.internal.push_back(sample->internalMs);
            samples.overhead.push_back(sample->overheadMs);
            if (recordAck) samples.ack.push_back(sample->ackMs);
            if (sample->animationCpuMs) {
                samples.animationCpu.push_back(*sample->animationCpuMs);
            }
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
        if (recordAck) {
            wakeRows_.push_back(
                WakeRow{prefix + "command ack", computeStats(samples.ack)});
        }
        if (!samples.animationCpu.empty()) {
            wakeRows_.push_back(
                WakeRow{prefix + "animation CPU",
                        computeStats(samples.animationCpu)});
        }
        return {};
    }

    Result<void> sampleHeavyOutput() {
        const std::string emitPath = workDir_ + "/emit";
        const std::string emittedPath = workDir_ + "/emitted";
        (void)::unlink(emittedPath.c_str());
        {
            std::ofstream emit(emitPath, std::ios::binary | std::ios::trunc);
            if (!emit) return pt::fail("cannot create " + emitPath);
        }

        MemValues peak;
        const auto mergeMax = [](std::optional<double>& dst,
                                 const std::optional<double>& src) {
            if (src && (!dst || *src > *dst)) dst = *src;
        };
        const int64_t deadline = nowNs() + 15LL * 1000000000LL;
        int64_t postEmitDeadline = 0;
        bool emitted = false;
        while (nowNs() < deadline) {
            const MemValues sample = readMemory(daemonPid_);
            mergeMax(peak.rss, sample.rss);
            mergeMax(peak.pss, sample.pss);
            mergeMax(peak.anonymous, sample.anonymous);
            mergeMax(peak.privateDirty, sample.privateDirty);
            if (!emitted && ::access(emittedPath.c_str(), F_OK) == 0) {
                emitted = true;
                postEmitDeadline = nowNs() + 400000000LL;
            }
            if (emitted && nowNs() >= postEmitDeadline) break;
            ::usleep(20 * 1000);
        }
        if (!emitted) {
            return pt::fail("benchmark shell did not finish heavy output");
        }
        memoryRows_.push_back(MemRow{"hidden heavy output peak", peak});

        // Let the hidden activity debounce and allocator trim finish.
        ::usleep(900 * 1000);
        memoryRows_.push_back(
            MemRow{"hidden after heavy output", readMemory(daemonPid_)});

        // Clear the scrollback through the ordinary config reload path.
        {
            std::ofstream config(configCopy_,
                                 std::ios::binary | std::ios::trunc);
            config << rewriteTermKey(configText_, "scrollback_bytes", "0");
            if (!config) return pt::fail("cannot rewrite " + configCopy_);
        }
        const size_t mark = events_.size();
        if (auto reloaded = socketCommand("reload"); !reloaded) {
            return std::unexpected(std::move(reloaded.error()));
        }
        auto applied = waitForLine(
            mark,
            [](const std::string& line) {
                return line.find("config reloaded from ") != std::string::npos;
            },
            "config reload");
        if (!applied) return std::unexpected(std::move(applied.error()));
        ::usleep(900 * 1000);
        memoryRows_.push_back(
            MemRow{"hidden after scrollback cleared", readMemory(daemonPid_)});
        return {};
    }

    Result<void> openAndSampleSettings() {
        // Three open/close cycles keep the first-open sample while also
        // catching capacity that would accumulate across repeated panels.
        constexpr int kSettingsCycles = 3;
        for (int cycle = 0; cycle < kSettingsCycles; ++cycle) {
            size_t mark = events_.size();
            auto openedCommand = socketCommand("settings");
            if (!openedCommand) {
                return std::unexpected(std::move(openedCommand.error()));
            }
            auto opened = waitForLine(
                mark,
                [](const std::string& line) {
                    return line.find("settings window opened") !=
                           std::string::npos;
                },
                "settings window opened");
            if (!opened) return std::unexpected(std::move(opened.error()));
            if (auto pumped = pumpLogFor(350000000LL); !pumped) return pumped;
            if (cycle == 0) {
                memoryRows_.push_back(
                    MemRow{"settings open", readMemory(daemonPid_)});
            }

            mark = events_.size();
            auto hideCommand = socketCommand("hide");
            if (!hideCommand) {
                return std::unexpected(std::move(hideCommand.error()));
            }
            auto hidden = waitForLine(mark, lineIsHidden,
                                      "window: hidden (settings close)");
            if (!hidden) return std::unexpected(std::move(hidden.error()));
            if (auto pumped = pumpLogFor(100000000LL); !pumped) return pumped;
            if (cycle == 0) {
                memoryRows_.push_back(MemRow{
                    "hidden after settings close", readMemory(daemonPid_)});
            }
        }
        memoryRows_.push_back(MemRow{
            "hidden after 3 settings cycles", readMemory(daemonPid_)});

        // The hidden idle revisit releases wake-sensitive frame caches after
        // the deep-idle delay; wait past it without waking the popup.
        if (auto pumped = pumpLogFor(2100000000LL); !pumped) return pumped;
        memoryRows_.push_back(
            MemRow{"hidden after 2s idle", readMemory(daemonPid_)});
        if (opt_.heavyOutput) {
            if (auto heavy = sampleHeavyOutput(); !heavy) return heavy;
        }
        printResults();
        return {};
    }

    void printResults() const {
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
    }

    struct WakeRow {
        std::string label;
        Stats stats;
    };

    struct MemRow {
        std::string label;
        MemValues values;
    };

    bool waitForDaemonExit(int timeoutMs) {
        const int64_t deadline =
            nowNs() + static_cast<int64_t>(timeoutMs) * 1000000;
        for (;;) {
            int status = 0;
            const pid_t r = ::waitpid(daemonPid_, &status, WNOHANG);
            if (r == daemonPid_ || (r < 0 && errno == ECHILD)) return true;
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) return true;
            if (nowNs() >= deadline) return false;
            ::usleep(10 * 1000);
        }
    }

    void sendQuitBestEffort() {
        if (socketPath_.empty()) return;
        sockaddr_un addr {};
        if (!fillSockAddr(socketPath_, &addr)) return;
        UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM, 0));
        if (!fd) return;
        if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&addr),
                      sizeof(addr)) == 0) {
            (void)sendAll(fd.get(), "quit\n");
        }
    }

    void cleanup() {
        if (logCopy_.is_open()) logCopy_.close();
        if (daemonPid_ > 0) {
            sendQuitBestEffort();
            if (!waitForDaemonExit(1000)) {
                (void)::kill(daemonPid_, SIGTERM);
                if (!waitForDaemonExit(200)) {
                    (void)::kill(daemonPid_, SIGKILL);
                    int status = 0;
                    (void)::waitpid(daemonPid_, &status, 0);
                }
            }
            daemonPid_ = -1;
        }
        logFd_.reset();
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
    std::string workDir_;
    std::string configCopy_;
    std::string configText_;
    std::string socketPath_;
    std::string keepLogPath_;
    std::string hostXdgRuntimeDir_;
    std::string waylandSource_;
    std::string waylandLocalDisplay_;
    bool hostWayland_ = false;
    bool enforceWayland_ = false;
    pid_t daemonPid_ = -1;
    UniqueFd logFd_;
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
        auto requireInt = [&](const char* flag, int minValue) -> int {
            auto value = parseIntOption(next(flag), minValue, 1000000);
            if (!value) {
                std::fprintf(stderr, "bench-wake: %s: %s\n", flag,
                             value.error().message.c_str());
                std::exit(2);
            }
            return *value;
        };
        if (arg == "--binary") {
            options.binary = next("--binary");
        } else if (arg == "--config") {
            options.config = next("--config");
        } else if (arg == "--runs") {
            options.runs = requireInt("--runs", 1);
        } else if (arg == "--warmup") {
            options.warmup = requireInt("--warmup", 0);
        } else if (arg == "--timeout") {
            options.timeoutSec = requireInt("--timeout", 1);
        } else if (arg == "--keep-logs") {
            options.keepLogs = next("--keep-logs");
        } else if (arg == "--fast-prompt") {
            options.fastPrompt = true;
        } else if (arg == "--heavy-output") {
            options.heavyOutput = true;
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
    auto result = benchmark.run();
    if (!result) {
        benchmark.printDiagnostics(result.error());
        return 1;
    }
    return 0;
}
