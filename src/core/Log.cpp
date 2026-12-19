#include "core/Log.h"

#include <fmt/chrono.h>

#include <fcntl.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <pthread.h>
#elif defined(__linux__)
#include <sys/syscall.h>
#endif

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <iterator>
#include <mutex>
#include <string>

namespace pt {
namespace {

// One previous generation is kept, so a long-running instance stays bounded
// at roughly twice this size.
constexpr std::uintmax_t kMaxLogBytes = 5 * 1024 * 1024;

// An atomic is not strictly required today -- main() sets the level before any
// worker thread starts -- but the I/O thread and the child reaper both log,
// so a relaxed read keeps the race out of the type system entirely.
std::atomic<int> gLevel{2};

// One mutex for the whole line. Background threads (the I/O thread and the
// child reaper) log failures while the main thread keeps logging, so the
// prefix, body, newline, and the file sink must be updated under one lock
// instead of interleaving mid-line.
std::mutex gMutex;

FILE* gFile = nullptr;
std::string gFilePath;
std::uintmax_t gFileBytes = 0;
bool gCanRotate = true;
const pid_t gPid = ::getpid();

struct LevelStyle {
    const char* tag;
    const char* color;
};

// Indexed by level: 0=error 1=warn 2=info 3=debug. The uppercase tag is the
// Maple Mono ligature trigger; see the comment in Log.h.
constexpr LevelStyle kStyles[] = {
    {"[ERROR]", "\x1b[31m"},  // red
    {"[WARN]", "\x1b[33m"},   // yellow
    {"[INFO]", "\x1b[32m"},   // green
    {"[DEBUG]", "\x1b[90m"},  // bright black / gray
};

// Color only when a person is reading the terminal. Redirected stderr (log
// files, systemd, launchd, the benchmark script) must stay free of escape
// codes, and NO_COLOR (https://no-color.org) opts out explicitly.
bool colorEnabled() {
    if (!::isatty(STDERR_FILENO)) return false;
    const char* noColor = std::getenv("NO_COLOR");
    if (noColor != nullptr && *noColor != '\0') return false;
    const char* term = std::getenv("TERM");
    if (term != nullptr && std::strcmp(term, "dumb") == 0) return false;
    return true;
}

std::uint64_t currentThreadId() noexcept {
    static thread_local const std::uint64_t id = [] {
#if defined(__APPLE__)
        std::uint64_t tid = 0;
        ::pthread_threadid_np(nullptr, &tid);
        return tid;
#elif defined(__linux__)
        return static_cast<std::uint64_t>(::syscall(SYS_gettid));
#else
        return std::uint64_t{0};
#endif
    }();
    return id;
}

struct ClockParts {
    std::tm local{};
    int millis = 0;
};

ClockParts nowParts() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
    ClockParts parts;
    localtime_r(&seconds, &parts.local);
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                            now.time_since_epoch()) %
                        1000;
    parts.millis = static_cast<int>(millis.count());
    return parts;
}

std::string makeLine(const ClockParts& parts, int level,
                     std::string_view message, bool withDate, bool color) {
    const LevelStyle& style = kStyles[level];
    const std::size_t tagLength = std::strlen(style.tag);
    // [INFO] and [WARN] are one column shorter than [DEBUG]/[ERROR]. Pad the
    // tag, never the inside of the brackets, so message columns line up and
    // the font ligature still matches.
    const std::string pad(7 - tagLength, ' ');

    std::string line;
    line.reserve(message.size() + 64);
    if (withDate) {
        fmt::format_to(std::back_inserter(line),
                       "{:%Y-%m-%d %H:%M:%S}.{:03d} ", parts.local,
                       parts.millis);
    } else {
        fmt::format_to(std::back_inserter(line), "{:%H:%M:%S} ", parts.local);
    }
    if (color) {
        line += style.color;
        line += style.tag;
        line += "\x1b[0m";
    } else {
        line += style.tag;
    }
    line += pad;
    fmt::format_to(std::back_inserter(line), " [pid {} tid {}] ", gPid,
                   currentThreadId());
    line += message;
    line += '\n';
    return line;
}

bool openFileLocked() {
    std::error_code ec;
    const std::filesystem::path path(gFilePath);
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    // O_CLOEXEC keeps the sink out of the pty helper and the shell it execs.
    const int fd = ::open(gFilePath.c_str(),
                          O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    FILE* file = ::fdopen(fd, "a");
    if (file == nullptr) {
        const int err = errno;
        ::close(fd);
        errno = err;
        return false;
    }
    std::setvbuf(file, nullptr, _IOLBF, 0);
    gFile = file;
    std::error_code sizeEc;
    const auto size = std::filesystem::file_size(path, sizeEc);
    gFileBytes = sizeEc ? 0 : static_cast<std::uintmax_t>(size);
    return true;
}

void closeFileLocked() {
    if (gFile != nullptr) {
        std::fclose(gFile);
        gFile = nullptr;
    }
    gFileBytes = 0;
}

// Called with the mutex held when the next line would push the file over the
// cap: keep one previous generation and start a fresh file. A failed rename
// disables further attempts for this process, so a read-only directory does
// not turn every log line into an open/rename/close cycle.
bool rotateLocked() {
    closeFileLocked();
    std::error_code ec;
    std::filesystem::rename(gFilePath, gFilePath + ".1", ec);
    const bool renamed = !ec;
    openFileLocked();
    return renamed;
}

void logEmitImpl(int level, std::string_view message) {
    const ClockParts parts = nowParts();
    const std::string errLine =
        makeLine(parts, level, message, /*withDate=*/false, colorEnabled());

    std::lock_guard<std::mutex> lock(gMutex);
    std::fwrite(errLine.data(), 1, errLine.size(), stderr);
    std::fflush(stderr);

    if (gFile == nullptr) return;
    const std::string fileLine =
        makeLine(parts, level, message, /*withDate=*/true, /*color=*/false);
    if (gFileBytes + fileLine.size() > kMaxLogBytes && gCanRotate) {
        if (!rotateLocked()) gCanRotate = false;
        if (gFile == nullptr) return;
    }
    std::fwrite(fileLine.data(), 1, fileLine.size(), gFile);
    // Flush per line: a crash right after a failure should still leave the
    // reason on disk for whoever collects the log.
    std::fflush(gFile);
    gFileBytes += fileLine.size();
}

}  // namespace

namespace detail {

bool logEnabled(int level) noexcept {
    return level == 0 || level <= gLevel.load(std::memory_order_relaxed);
}

void logEmit(int level, std::string_view message) noexcept {
    try {
        logEmitImpl(level, message);
    } catch (...) {  // NOLINT(bugprone-empty-catch)
        // Logging is best-effort: allocation or I/O failures must not crash
        // the terminal.
    }
}

}  // namespace detail

void logSetLevel(int level) { gLevel.store(level, std::memory_order_relaxed); }

Result<void> logSetFile(std::string_view path) {
    std::lock_guard<std::mutex> lock(gMutex);
    closeFileLocked();
    gFilePath.clear();
    gCanRotate = true;
    if (path.empty()) return {};

    gFilePath.assign(path);
    std::error_code ec;
    const auto size = std::filesystem::file_size(gFilePath, ec);
    if (!ec && size > kMaxLogBytes) {
        std::filesystem::rename(gFilePath, gFilePath + ".1", ec);
        if (ec) gCanRotate = false;
    }
    if (!openFileLocked()) {
        const int err = errno;
        gFilePath.clear();
        return fail(fmt::format("cannot open {}: {}", path,
                                std::strerror(err)), err);
    }
    return {};
}

std::string logFile() {
    std::lock_guard<std::mutex> lock(gMutex);
    return gFilePath;
}

std::string logResolvePath() {
    const char* home = std::getenv("HOME");
    const bool haveHome = home != nullptr && *home != '\0';

    if (const char* override = std::getenv("POPTERM_LOG_FILE");
        override != nullptr && *override != '\0') {
        const std::string value(override);
        if (value == "none" || value == "0") return {};
        if (value.rfind("~/", 0) == 0) {
            if (!haveHome) return {};
            return std::string(home) + value.substr(1);
        }
        return value;
    }

    if (!haveHome) return {};
#if defined(__APPLE__)
    return std::string(home) + "/Library/Logs/popterm/popterm.log";
#else
    const char* state = std::getenv("XDG_STATE_HOME");
    const std::string base = (state != nullptr && state[0] == '/')
                                 ? std::string(state)
                                 : std::string(home) + "/.local/state";
    return base + "/popterm/popterm.log";
#endif
}

}  // namespace pt
