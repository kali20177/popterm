// Reads another process's current working directory.
//
// Used to seed a new tab or pane with the directory the focused shell is in.
// The query is best-effort on purpose: the process may exit between reading
// its pid and the lookup, and the OS may deny it, neither of which is worth a
// log line. Linux reads /proc/<pid>/cwd (readlink); macOS asks libproc for the
// vnode path info (PROC_PIDVNODEPATHINFO).
#pragma once

#include <string>

namespace pt {

// Empty when the directory cannot be read: a pid that no longer exists, a
// kernel without the query, or a permission failure.
std::string processWorkingDirectory(int pid);

}  // namespace pt
