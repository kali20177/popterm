#include "platform/ProcessCwd.h"

#include <algorithm>
#include <cstring>
#include <vector>

#if defined(__linux__)
#include <unistd.h>
#elif defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#endif

namespace pt {
namespace {

#if defined(__linux__)
// Linux paths cannot exceed PATH_MAX; the growth loop only exists to avoid
// guessing readlink()'s buffer size up front.
constexpr size_t kMaxProcCwdBytes = 4096;

// /proc/<pid>/cwd is a magic symlink: readlink returns the path without
// following it in the process's own namespace. A path longer than the buffer
// is truncated, so grow until the result fits (or the platform limit is hit).
std::string linuxProcessCwd(int pid) {
    const std::string link = "/proc/" + std::to_string(pid) + "/cwd";
    std::vector<char> buffer(256);
    for (;;) {
        const ssize_t size =
            ::readlink(link.c_str(), buffer.data(), buffer.size());
        if (size <= 0) return {};
        if (static_cast<size_t>(size) < buffer.size()) {
            return std::string(buffer.data(), static_cast<size_t>(size));
        }
        if (buffer.size() >= kMaxProcCwdBytes) return {};
        buffer.resize(std::min(buffer.size() * 2, kMaxProcCwdBytes));
    }
}
#elif defined(__APPLE__)
std::string macProcessCwd(int pid) {
    proc_vnodepathinfo info{};
    const int size = proc_pidinfo(pid, PROC_PIDVNODEPATHINFO, 0, &info,
                                  static_cast<int>(sizeof(info)));
    if (size != static_cast<int>(sizeof(info))) return {};
    const char* path = info.pvi_cdir.vip_path;
    const size_t length = ::strnlen(path, sizeof(info.pvi_cdir.vip_path));
    return length == 0 ? std::string{} : std::string(path, length);
}
#endif

}  // namespace

std::string processWorkingDirectory(int pid) {
    if (pid <= 0) return {};
#if defined(__linux__)
    return linuxProcessCwd(pid);
#elif defined(__APPLE__)
    return macProcessCwd(pid);
#else
    (void)pid;
    return {};
#endif
}

}  // namespace pt
