// Linux needs _GNU_SOURCE for posix_openpt()/grantpt()/ptsname() and the
// closefrom file action used by spawnViaHelper().
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include "term/Pty.h"

#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "term/ChildReaper.h"

extern char** environ;

namespace pt {
namespace {

// The spawn helper receives this fd through a posix_spawn file action. It
// reports progress on it: 1 = slave open and cwd applied, 2 = exec failed,
// 3 = chdir failed, 4 = slave open failed, 5 = setsid failed. EOF after 1
// means execve() succeeded (the fd is close-on-exec in the helper).
constexpr int kReadyFd = 3;
constexpr char kReady = 1;
constexpr char kExecFailed = 2;
constexpr char kChdirFailed = 3;
constexpr char kSlaveFailed = 4;
constexpr char kSessionFailed = 5;
constexpr int kReadyTimeoutMs = 500;
constexpr int kExecTimeoutMs = 500;

// Set in the helper's environment until runPtyHelper() removes it before
// exec'ing the shell. If a binary that links Pty forgets to dispatch the
// helper, the re-executed copy runs its normal startup with this set, and
// Pty::spawn() refuses to recurse instead of forking until the process table
// is exhausted.
constexpr const char* kHelperDepthEnv = "POPTERM_PTY_HELPER_DEPTH";


void setErr(std::string* err, const char* what, int code = errno) {
    if (!err) return;
    *err = std::string(what) + ": " + std::strerror(code);
}

std::string envValue(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string();
}

std::string baseName(std::string_view path) {
    const size_t slash = path.find_last_of('/');
    return std::string(slash == std::string_view::npos ? path
                                                       : path.substr(slash + 1));
}

// Environment: inherited entries, overridden by options.env. The terminal
// emulator owns TERM/COLORTERM/TERM_PROGRAM: a launcher's TERM (dumb, tmux,
// screen, ...) describes the *launcher's* terminal, not this pty, and leaks
// shell-side quirks such as zsh's "?prompt" under TERM=dumb.
std::vector<std::string> buildEnvironment(
    const std::vector<std::string>& overrides) {
    std::vector<std::pair<std::string, std::string>> extra;
    for (const std::string& entry : overrides) {
        const size_t eq = entry.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        const std::string key = entry.substr(0, eq);
        const std::string value = entry.substr(eq + 1);
        bool replaced = false;
        for (auto& kv : extra) {
            if (kv.first == key) {
                kv.second = value;
                replaced = true;
                break;
            }
        }
        if (!replaced) extra.emplace_back(key, value);
    }

    auto isOverridden = [&extra](std::string_view key) {
        for (const auto& kv : extra) {
            if (kv.first == key) return true;
        }
        return false;
    };

    auto isTerminalEnv = [](std::string_view key) {
        return key == "TERM" || key == "COLORTERM" ||
               key == "TERM_PROGRAM" || key == "TERM_PROGRAM_VERSION";
    };

    std::vector<std::string> env;
    if (environ) {
        for (char** it = environ; *it; ++it) {
            const std::string_view entry(*it);
            const size_t eq = entry.find('=');
            const std::string_view key =
                eq == std::string_view::npos ? entry : entry.substr(0, eq);
            if (isOverridden(key)) continue;
            if (isTerminalEnv(key)) continue;
            env.emplace_back(entry);
        }
    }
    for (const auto& kv : extra) env.push_back(kv.first + "=" + kv.second);

    auto addDefault = [&env, &isOverridden](std::string_view key,
                                            std::string_view value) {
        if (isOverridden(key)) return;
        env.emplace_back(std::string(key) + "=" + std::string(value));
    };
    addDefault("TERM", "xterm-256color");
    addDefault("COLORTERM", "truecolor");
    addDefault("TERM_PROGRAM", "popterm");
#if defined(POPTERM_VERSION)
    addDefault("TERM_PROGRAM_VERSION", POPTERM_VERSION);
#else
    addDefault("TERM_PROGRAM_VERSION", "0.1.0");
#endif
    return env;
}

std::vector<char*> toArgv(std::vector<std::string>& storage) {
    std::vector<char*> argv;
    argv.reserve(storage.size() + 1);
    for (std::string& s : storage) argv.push_back(s.data());
    argv.push_back(nullptr);
    return argv;
}

bool applyWinsize(int fd, int cols, int rows) {
    struct winsize ws {};
    ws.ws_col = static_cast<unsigned short>(cols);
    ws.ws_row = static_cast<unsigned short>(rows);
    return ::ioctl(fd, TIOCSWINSZ, &ws) == 0;
}

// Darwin silently drops a master-side TIOCSWINSZ while no slave is open.
// spawnViaHelper() waits until the helper has opened the slave before
// returning, so resize() only needs this fallback where the master ioctl
// actually fails.
bool applyWinsizeViaSlave(const char* slaveName, int cols, int rows) {
    if (!slaveName) return false;
    const int fd = ::open(slaveName, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool ok = applyWinsize(fd, cols, rows);
    ::close(fd);
    return ok;
}

bool isDirectory(const std::string& path) {
    struct stat st {};
    return !path.empty() && ::stat(path.c_str(), &st) == 0 &&
           S_ISDIR(st.st_mode);
}

// Short bounded sleep for the reap grace. poll(nullptr, 0, ms) is portable
// POSIX and does not touch the C++ runtime.
void pollMs(int ms) { (void)::poll(nullptr, 0, ms); }

// SIGKILL + reap, bounded. Used when spawn fails before the child can be
// handed to a Pty object.
void killAndReapChild(pid_t pid) {
    if (pid <= 0) return;
    ::kill(pid, SIGKILL);
    int status = 0;
    for (int waited = 0; waited < 500; waited += 10) {
        const pid_t r = ::waitpid(pid, &status, WNOHANG);
        if (r == pid || (r < 0 && errno == ECHILD)) return;
        if (r < 0 && errno != EINTR) return;
        pollMs(10);
    }
}

// Resolves `shell` against the effective PATH before fork(), so the child can
// call execve() (async-signal-safe) instead of execvp() (which searches PATH
// and may allocate).
std::string resolveExecutable(const std::string& shell,
                              const std::vector<std::string>& env) {
    if (shell.find('/') != std::string::npos) return shell;
    std::string path;
    for (const std::string& entry : env) {
        if (entry.starts_with("PATH=")) {
            path = entry.substr(5);
            break;
        }
    }
    if (path.empty()) path = "/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin";
    size_t start = 0;
    for (;;) {
        const size_t end = path.find(':', start);
        std::string dir =
            path.substr(start, end == std::string::npos ? std::string::npos
                                                        : end - start);
        if (dir.empty()) dir = ".";
        const std::string candidate = dir + "/" + shell;
        if (::access(candidate.c_str(), X_OK) == 0) return candidate;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return {};
}

void helperReport(int fd, char message) {
    ssize_t n;
    do {
        n = ::write(fd, &message, 1);
    } while (n < 0 && errno == EINTR);
}

std::string selfExecutablePath() {
#if defined(__APPLE__)
    char buffer[PATH_MAX];
    uint32_t size = sizeof(buffer);
    if (::_NSGetExecutablePath(buffer, &size) != 0) return {};
    return buffer;
#elif defined(__linux__)
    char buffer[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (n <= 0) return {};
    return std::string(buffer, static_cast<size_t>(n));
#else
    return {};
#endif
}

std::string helperMessageText(char message, const std::string& slaveName,
                              const std::string& cwd) {
    switch (message) {
        case kChdirFailed:
            return "pty helper: cannot chdir to " + cwd;
        case kSlaveFailed:
            return "pty helper: cannot open " + slaveName;
        case kSessionFailed:
            return "pty helper: setsid failed";
        case kExecFailed:
            return "pty helper: exec failed";
        default:
            return "pty helper: unexpected readiness byte";
    }
}

// 1 = one byte read, 0 = EOF (peer closed / exec succeeded), -1 = timeout or
// error.
int pollByte(int fd, char* out, int timeoutMs) {
    struct pollfd pfd {fd, POLLIN, 0};
    int ready;
    do {
        ready = ::poll(&pfd, 1, timeoutMs);
    } while (ready < 0 && errno == EINTR);
    if (ready <= 0) return -1;
    ssize_t n;
    do {
        n = ::read(fd, out, 1);
    } while (n < 0 && errno == EINTR);
    if (n == 1) return 1;
    if (n == 0) return 0;
    return -1;
}

// Spawns `self --pty-helper ...` with posix_spawn(). posix_spawn is safe to
// call from a multithreaded process, unlike fork(); the helper (a fresh
// process) performs setsid() and opens the slave, so the child is a session
// leader with a controlling terminal. The target shell is exec'ed in place, so
// the helper's pid is the shell's pid.
bool spawnViaHelper(int master, const char* slaveName,
                    const std::vector<std::string>& args,
                    const std::string& exePath, std::vector<char*>& envp,
                    const std::string& cwd, bool cwdOk, int cols, int rows,
                    pid_t* pid, std::string* err) {
    const std::string self = selfExecutablePath();
    if (self.empty()) {
        if (err) *err = "cannot determine the popterm executable path";
        return false;
    }

    int raw[2] = {-1, -1};
    if (::pipe(raw) != 0) {
        setErr(err, "pipe");
        return false;
    }
    // Move both ends away from fd 3 (the helper's readiness fd) and from
    // stdio (which the helper redirects onto the slave). F_DUPFD_CLOEXEC
    // keeps them close-on-exec.
    int ready[2] = {-1, -1};
    int dupErr = 0;
    for (int i = 0; i < 2; ++i) {
        ready[i] = ::fcntl(raw[i], F_DUPFD_CLOEXEC, 10);
        if (ready[i] < 0 && dupErr == 0) dupErr = errno;
    }
    for (int fd : raw) ::close(fd);
    if (ready[0] < 0 || ready[1] < 0) {
        setErr(err, "fcntl(F_DUPFD_CLOEXEC)", dupErr);
        for (int fd : ready) {
            if (fd >= 0) ::close(fd);
        }
        return false;
    }

    std::vector<std::string> helperArgs;
    helperArgs.reserve(args.size() + 7);
    helperArgs.push_back(self);
    helperArgs.push_back("--pty-helper");
    helperArgs.push_back(slaveName);
    helperArgs.push_back(cwdOk ? cwd : std::string());
    helperArgs.push_back(exePath);
    helperArgs.push_back("--");
    helperArgs.insert(helperArgs.end(), args.begin(), args.end());
    std::vector<char*> helperArgv = toArgv(helperArgs);

    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    int rc = ::posix_spawn_file_actions_init(&fa);
    if (rc != 0) {
        setErr(err, "posix_spawn_file_actions_init", rc);
        ::close(ready[0]);
        ::close(ready[1]);
        return false;
    }
    rc = ::posix_spawnattr_init(&attr);
    if (rc != 0) {
        setErr(err, "posix_spawnattr_init", rc);
        ::posix_spawn_file_actions_destroy(&fa);
        ::close(ready[0]);
        ::close(ready[1]);
        return false;
    }

    if (rc == 0) rc = ::posix_spawn_file_actions_adddup2(
                       &fa, ready[1], kReadyFd);
    if (rc == 0) rc = ::posix_spawn_file_actions_addclose(&fa, ready[0]);
    if (rc == 0 && ready[1] != kReadyFd) {
        rc = ::posix_spawn_file_actions_addclose(&fa, ready[1]);
    }
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT)
    // macOS: close every descriptor except the readiness pipe, so the helper
    // (and then the shell) cannot inherit unrelated app fds.
    if (rc == 0) rc = ::posix_spawn_file_actions_addinherit_np(&fa, kReadyFd);
#elif defined(__GLIBC__) && defined(__GLIBC_PREREQ) && \
    __GLIBC_PREREQ(2, 34)
    // glibc: the readiness fd is 3; close everything above it at exec.
    if (rc == 0) rc = ::posix_spawn_file_actions_addclosefrom_np(&fa, 4);
#endif

    // A launcher may have blocked signals (the mask survives exec) or left
    // some ignored; the shell needs an empty mask and default dispositions for
    // job control. The reaper itself does not touch the process signal mask.
    sigset_t empty;
    sigemptyset(&empty);
    sigset_t defaults;
    sigemptyset(&defaults);
    for (const int sig : {SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGPIPE, SIGCHLD,
                          SIGTSTP, SIGTTIN, SIGTTOU}) {
        sigaddset(&defaults, sig);
    }
    if (rc == 0) rc = ::posix_spawnattr_setsigmask(&attr, &empty);
    if (rc == 0) rc = ::posix_spawnattr_setsigdefault(&attr, &defaults);
    if (rc == 0) {
        short spawnFlags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#if defined(POSIX_SPAWN_CLOEXEC_DEFAULT)
        spawnFlags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
        rc = ::posix_spawnattr_setflags(&attr, spawnFlags);
    }
    if (rc == 0) {
        rc = ::posix_spawn(pid, self.c_str(), &fa, &attr,
                           helperArgv.data(), envp.data());
    }

    ::posix_spawnattr_destroy(&attr);
    ::posix_spawn_file_actions_destroy(&fa);
    ::close(ready[1]);
    if (rc != 0) {
        ::close(ready[0]);
        setErr(err, "posix_spawn", rc);
        return false;
    }

    char message = 0;
    const int readyResult = pollByte(ready[0], &message, kReadyTimeoutMs);
    if (readyResult != 1 || message != kReady) {
        if (err) {
            *err = readyResult == 1
                       ? helperMessageText(message, slaveName, cwd)
                       : "pty helper did not become ready";
        }
        ::close(ready[0]);
        killAndReapChild(*pid);
        return false;
    }

    // EOF now means execve() succeeded; a byte is the helper's exec failure.
    const int execResult = pollByte(ready[0], &message, kExecTimeoutMs);
    ::close(ready[0]);
    if (execResult != 0) {
        if (err) {
            *err = execResult == 1
                       ? helperMessageText(message, slaveName, cwd)
                       : "timed out waiting for exec in the pty helper";
        }
        killAndReapChild(*pid);
        return false;
    }

    // The slave is open now, so Darwin keeps this winsize too.
    (void)applyWinsize(master, cols, rows);
    return true;
}

}  // namespace

bool isPtyHelperInvocation(int argc, char** argv) {
    return argc >= 2 && argv != nullptr && argv[1] != nullptr &&
           std::string_view(argv[1]) == "--pty-helper";
}

// Runs in the freshly spawned helper process. Never returns on success: the
// shell replaces this process via execve(), so the parent's pid stays valid.
int runPtyHelper(int argc, char** argv) {
    if (argc < 7 || std::string_view(argv[5]) != "--") return 127;

    // fd 3 must be the private readiness pipe. A manual invocation (or a
    // caller that passed a different descriptor) must not write into it.
    struct stat readyStat {};
    if (::fstat(kReadyFd, &readyStat) != 0 || !S_ISFIFO(readyStat.st_mode)) {
        return 127;
    }

    const char* slaveName = argv[2];
    const char* cwd = argv[3];
    const char* exePath = argv[4];

    // The helper is its own session leader before it opens the slave: the
    // first tty opened without O_NOCTTY then becomes the controlling terminal.
    if (::setsid() < 0) {
        helperReport(kReadyFd, kSessionFailed);
        return 127;
    }
    const int slave = ::open(slaveName, O_RDWR);
    if (slave < 0) {
        helperReport(kReadyFd, kSlaveFailed);
        return 127;
    }
    if (::dup2(slave, 0) < 0 || ::dup2(slave, 1) < 0 ||
        ::dup2(slave, 2) < 0) {
        helperReport(kReadyFd, kSlaveFailed);
        return 127;
    }
    if (slave > 2) ::close(slave);

    if (cwd[0] != '\0' && ::chdir(cwd) != 0) {
        helperReport(kReadyFd, kChdirFailed);
        return 127;
    }
    helperReport(kReadyFd, kReady);

    // The shell must not inherit the recursion guard: it would break a
    // popterm launched from inside this terminal.
    ::unsetenv(kHelperDepthEnv);

    // Close the report pipe on exec so the parent sees EOF = exec succeeded.
    // Without CLOEXEC the parent would time out and kill a healthy shell.
    const int fdFlags = ::fcntl(kReadyFd, F_GETFD, 0);
    if (fdFlags < 0 ||
        ::fcntl(kReadyFd, F_SETFD, fdFlags | FD_CLOEXEC) != 0) {
        helperReport(kReadyFd, kExecFailed);
        return 127;
    }

    std::vector<char*> args;
    args.reserve(static_cast<size_t>(argc - 6) + 1);
    for (int i = 6; i < argc; ++i) args.push_back(argv[i]);
    args.push_back(nullptr);

    ::execve(exePath, args.data(), environ);
    helperReport(kReadyFd, kExecFailed);
    return 127;
}

Pty::~Pty() { terminate(); }

bool Pty::spawn(const PtyOptions& options, std::string* err) {
    if (master_ >= 0) {
        if (err) *err = "pty is already open";
        return false;
    }
    if (const char* depth = std::getenv(kHelperDepthEnv);
        depth && *depth != '\0' && std::atoi(depth) > 0) {
        if (err) {
            *err = "pty helper recursion: this executable must dispatch "
                   "isPtyHelperInvocation()/runPtyHelper() in main";
        }
        return false;
    }

    // Every child is reaped on this thread; start it lazily for embedders that
    // did not do so during startup. Idempotent and cheap.
    ChildReaper::instance().start();

    const int master = ::posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (master < 0) {
        setErr(err, "posix_openpt");
        return false;
    }
    if (::grantpt(master) != 0 || ::unlockpt(master) != 0) {
        setErr(err, "grantpt/unlockpt");
        ::close(master);
        return false;
    }
    const char* slaveName = ::ptsname(master);
    if (!slaveName) {
        setErr(err, "ptsname");
        ::close(master);
        return false;
    }

    const int cols = options.cols > 0 ? options.cols : 80;
    const int rows = options.rows > 0 ? options.rows : 24;

    // Non-blocking master: the UI thread must never stall on a full pty.
    const int statusFlags = ::fcntl(master, F_GETFL, 0);
    if (statusFlags >= 0) {
        ::fcntl(master, F_SETFL, statusFlags | O_NONBLOCK);
    }

    std::string shell = options.shell;
    if (shell.empty()) shell = envValue("SHELL");
    if (shell.empty()) shell = "/bin/sh";

    std::vector<std::string> args;
    args.reserve(options.args.size() + 1);
    args.push_back("-" + baseName(shell));
    for (const std::string& arg : options.args) args.push_back(arg);

    std::vector<std::string> envStore = buildEnvironment(options.env);
    // The helper is this executable re-executed; mark the copy so a binary
    // that forgot the helper dispatch cannot recursively spawn more helpers.
    // runPtyHelper() removes it before exec'ing the shell.
    for (auto it = envStore.begin(); it != envStore.end();) {
        if (it->rfind("POPTERM_PTY_HELPER_DEPTH=", 0) == 0) {
            it = envStore.erase(it);
        } else {
            ++it;
        }
    }
    envStore.emplace_back("POPTERM_PTY_HELPER_DEPTH=1");

    std::string cwd = options.cwd;
    if (cwd.empty()) cwd = envValue("HOME");
    const bool cwdOk = isDirectory(cwd);

    std::vector<char*> envp = toArgv(envStore);

    // Resolve the shell in the parent against the *effective* environment:
    // posix_spawnp/execvp search the caller's PATH, not the envp passed here.
    const std::string exePath = resolveExecutable(shell, envStore);
    if (exePath.empty()) {
        if (err) *err = "shell not found on PATH: " + shell;
        ::close(master);
        return false;
    }

    pid_t pid = -1;
    if (!spawnViaHelper(master, slaveName, args, exePath, envp, cwd, cwdOk,
                        cols, rows, &pid, err)) {
        ::close(master);
        return false;
    }

    master_ = master;
    pid_ = static_cast<int>(pid);
    return true;
}

void Pty::close() {
    if (master_ >= 0) {
        ::close(master_);
        master_ = -1;
    }
    // The child is still reaped by ChildReaper (waitpid(-1)); closing the
    // master only hangs up the terminal. It is not signalled here.
}

void Pty::terminate() {
    if (master_ >= 0) {
        ::close(master_);
        master_ = -1;
    }

    const int pid = pid_;
    if (pid <= 0) return;
    pid_ = -1;
    // Fire-and-forget: SIGHUP now, SIGKILL after a short grace, reaped on the
    // ChildReaper thread. Never blocks the UI thread.
    ChildReaper::instance().terminate(pid);
}

bool Pty::write(std::string_view bytes) {
    if (master_ < 0) return false;
    size_t offset = 0;
    while (offset < bytes.size()) {
        const ssize_t n =
            ::write(master_, bytes.data() + offset, bytes.size() - offset);
        if (n > 0) {
            offset += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        return false;  // EAGAIN or a hard error
    }
    return true;
}

bool Pty::resize(int cols, int rows) {
    if (master_ < 0 || cols <= 0 || rows <= 0) return false;
    if (applyWinsize(master_, cols, rows)) return true;
    // ptsname() reuses a static buffer; resize() is a main-thread call.
    return applyWinsizeViaSlave(::ptsname(master_), cols, rows);
}

int Pty::tryReap() {
    if (pid_ <= 0) return -1;
    const int code = ChildReaper::instance().takeStatus(pid_);
    if (code >= 0) pid_ = -1;
    return code;
}

}  // namespace pt
