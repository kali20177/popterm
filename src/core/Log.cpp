#include "core/Log.h"

#include <cstdio>
#include <ctime>

namespace pt {
namespace {
int gLevel = 2;

void vlog(const char* tag, const char* fmt, va_list ap) {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%H:%M:%S", &tm);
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
