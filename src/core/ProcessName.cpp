#include "core/ProcessName.h"

#include <pthread.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <array>
#include <cstdlib>
#elif defined(__linux__)
#include <sys/prctl.h>
#endif

#include <cstdio>
#include <string>

namespace pt {
namespace {

#if defined(__APPLE__)
// MAXTHREADNAMESIZE (64) includes the NUL terminator.
constexpr std::size_t kThreadNameMax = 63;
#else
// The kernel's comm field is 16 bytes including the NUL terminator.
constexpr std::size_t kThreadNameMax = 15;
#endif

std::string truncated(std::string_view name) {
    if (name.size() > kThreadNameMax) name = name.substr(0, kThreadNameMax);
    return std::string(name);
}

#if defined(__APPLE__)
// setprogname() keeps a pointer instead of copying, so the storage must
// outlive the call (and stay valid across later renames).
std::array<char, kThreadNameMax + 1> gProgramName{};
#endif

}  // namespace

void setProcessName(std::string_view name) {
    if (name.empty()) return;
#if defined(__linux__)
    const std::string value = truncated(name);
    (void)::prctl(PR_SET_NAME, value.c_str(), 0, 0, 0);
#elif defined(__APPLE__)
    const std::string value = truncated(name);
    std::snprintf(gProgramName.data(), gProgramName.size(), "%s",
                  value.c_str());
    ::setprogname(gProgramName.data());
#else
    (void)name;
#endif
}

void setCurrentThreadName(std::string_view name) {
    if (name.empty()) return;
    const std::string value = truncated(name);
#if defined(__APPLE__)
    (void)::pthread_setname_np(value.c_str());
#elif defined(__linux__)
    (void)::pthread_setname_np(::pthread_self(), value.c_str());
#else
    (void)value;
#endif
}

std::string processName() {
#if defined(__APPLE__)
    if (const char* name = ::getprogname()) return name;
    return {};
#elif defined(__linux__)
    // /proc/self/comm is the thread-group leader's comm, i.e. the process
    // name, regardless of which thread asks.
    FILE* file = std::fopen("/proc/self/comm", "r");
    if (file == nullptr) return {};
    char buffer[kThreadNameMax + 1] = {};
    const std::size_t n = std::fread(buffer, 1, kThreadNameMax, file);
    std::fclose(file);
    std::string name(buffer, n);
    while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) {
        name.pop_back();
    }
    return name;
#else
    return {};
#endif
}

std::string currentThreadName() {
#if defined(__APPLE__) || defined(__linux__)
    char buffer[kThreadNameMax + 1] = {};
    if (::pthread_getname_np(::pthread_self(), buffer, sizeof(buffer)) == 0) {
        return buffer;
    }
#endif
    return {};
}

}  // namespace pt
