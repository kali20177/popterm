#include "core/Log.h"

#include <cstdio>
#include <ctime>
#include <mutex>

namespace pt {
namespace {
int gLevel = 2;

// One mutex for the whole line. Background threads (the I/O thread and the
// child reaper) log failures while the main thread keeps logging, so the
// prefix, body and newline must be emitted under a lock instead of
// interleaving mid-line.
std::mutex gLogMutex;

void vlog(const char* tag, const char* fmt, va_list ap) {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%H:%M:%S", &tm);
    std::lock_guard<std::mutex> lock(gLogMutex);
    std::fprintf(stderr, "[%s] %s ", stamp, tag);
    std::vfprintf(stderr, fmt, ap);
    std::fputc('\n', stderr);
}
}  // namespace

void logSetLevel(int level) { gLevel = level; }

void logInfo(const char* fmt, ...) {
    if (gLevel < 2) return;
    va_list ap;
    va_start(ap, fmt);
    vlog("info", fmt, ap);
    va_end(ap);
}

void logWarn(const char* fmt, ...) {
    if (gLevel < 1) return;
    va_list ap;
    va_start(ap, fmt);
    vlog("warn", fmt, ap);
    va_end(ap);
}

void logError(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vlog("error", fmt, ap);
    va_end(ap);
}

}  // namespace pt
