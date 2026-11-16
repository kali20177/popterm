#pragma once

#include <string>
#include <string_view>

namespace pt {

// Best-effort OS-visible names for debuggers and profilers.
//
// Linux: setProcessName() writes the kernel comm via prctl(PR_SET_NAME). The
// main thread's comm *is* the process name, so the main thread stays
// "popterm"; only worker threads get a suffix. Thread names are limited to 15
// bytes and are truncated.
//
// macOS: setCurrentThreadName() names the calling thread (visible in sample,
// Instruments, lldb and crash reports). Activity Monitor/ps take the process
// name from the bundle/executable, which no public API can change;
// setProcessName() only updates getprogname().

void setProcessName(std::string_view name);
void setCurrentThreadName(std::string_view name);

std::string processName();
std::string currentThreadName();

}  // namespace pt
