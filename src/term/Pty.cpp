// Linux needs _GNU_SOURCE for posix_spawn_file_actions_addchdir_np().
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include "term/Pty.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern char** environ;

namespace pt {
namespace {

#if defined(__APPLE__)
#define PT_HAVE_SPAWN_CHDIR 1
#elif defined(__GLIBC__) && defined(__GLIBC_PREREQ) && \
    __GLIBC_PREREQ(2, 29)
#define PT_HAVE_SPAWN_CHDIR 1
#endif

// Darwin accepts POSIX_SPAWN_SETSID and creates a new session, but the child
// still ends up without a controlling terminal (file actions run before the
// session change, so tcgetpgrp() on the slave fails). That breaks job control
// and signal generation, so macOS uses the fork path below.
#if defined(POSIX_SPAWN_SETSID) && !defined(__APPLE__)
#define PT_USE_POSIX_SPAWN 1
#endif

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
// spawnFork() waits until the child has opened the slave before returning, so
// resize() only needs this fallback for platforms where the master ioctl
// actually fails.
bool applyWinsizeViaSlave(const char* slaveName, int cols, int rows) {    if (!slaveName) return false;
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

#if defined(PT_USE_POSIX_SPAWN) && defined(PT_HAVE_SPAWN_CHDIR)
int addChdir(posix_spawn_file_actions_t* fa, const std::string& dir) {
#if defined(__APPLE__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    return ::posix_spawn_file_actions_addchdir_np(fa, dir.c_str());
#pragma clang diagnostic pop
#else
    return ::posix_spawn_file_actions_addchdir_np(fa, dir.c_str());
#endif
}
#endif

#if defined(PT_USE_POSIX_SPAWN)
bool spawnPosix(int master, const char* slaveName, const std::string& shell,
                std::vector<char*>& argv, std::vector<char*>& envp,
                const std::string& cwd, pid_t* pid, std::string* err) {
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    int rc = ::posix_spawn_file_actions_init(&fa);
    if (rc != 0) {
        setErr(err, "posix_spawn_file_actions_init", rc);
        return false;
    }
    rc = ::posix_spawnattr_init(&attr);
    if (rc != 0) {
        ::posix_spawn_file_actions_destroy(&fa);
        setErr(err, "posix_spawnattr_init", rc);
        return false;
    }

    rc = ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
    if (rc == 0) {
        rc = ::posix_spawn_file_actions_addopen(&fa, 0, slaveName, O_RDWR, 0);
    }
    if (rc == 0) rc = ::posix_spawn_file_actions_adddup2(&fa, 0, 1);
    if (rc == 0) rc = ::posix_spawn_file_actions_adddup2(&fa, 0, 2);
    if (rc == 0 && master > 2) {
        rc = ::posix_spawn_file_actions_addclose(&fa, master);
    }
#if defined(PT_HAVE_SPAWN_CHDIR)
    if (rc == 0 && isDirectory(cwd)) rc = addChdir(&fa, cwd);
#else
    if (rc == 0 && !cwd.empty()) rc = ENOTSUP;
#endif
    if (rc == 0) {
        rc = ::posix_spawnp(pid, shell.c_str(), &fa, &attr, argv.data(),
                            envp.data());
    }

    ::posix_spawnattr_destroy(&attr);
    ::posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        setErr(err, "posix_spawnp", rc);
        return false;
    }
    return true;
}
#endif  // PT_USE_POSIX_SPAWN

// Residual risk: on macOS this fork() runs after SDL and the I/O thread have
// started whenever a tab is spawned lazily. POSIX only guarantees
// async-signal-safe calls in a child forked from a multithreaded process, and
// although everything below the fork is restricted to async-signal-safe libc
// calls with all paths/buffers preallocated in the parent, libc locks held by
// another thread at fork time are not guaranteed to be reinitialised. The
// complete fix is an exec broker process; that is deliberately out of scope
// for this pass.
//
// Preconditions: exePath, cwd, argv and envp are owned by the caller and stay
// alive for the duration of the call. cwdOk/xset are precomputed so the child
// does not stat() or build a winsize struct after fork.
bool spawnFork(int master, const char* slaveName, const std::string& exePath,
               std::vector<char*>& argv, std::vector<char*>& envp,
               const std::string& cwd, bool cwdOk, int cols, int rows,
               pid_t* pid, std::string* err) {
    // Readiness pipe: the parent returns from spawn() only after the child has
    // opened the slave, so later TIOCSWINSZ calls cannot land on a pty whose
    // slave does not exist yet (Darwin drops those silently).
    int raw[2] = {-1, -1};
    if (::pipe(raw) != 0) {
        setErr(err, "pipe");
        return false;
    }
    // If stdio was closed before launch, pipe() can return fd 0/1. The child
    // then redirects 0/1/2 onto the slave, which would clobber the readiness
    // pipe (and write its readiness byte into the shell's stdin). Move both
    // ends to >= 3 first. F_DUPFD_CLOEXEC keeps CLOEXEC on the write end, so
    // it still closes on a successful exec and reports EOF.
    int ready[2] = {-1, -1};
    int dupErr = 0;
    for (int i = 0; i < 2; ++i) {
        ready[i] = ::fcntl(raw[i], F_DUPFD_CLOEXEC, 3);
        if (ready[i] < 0 && dupErr == 0) dupErr = errno;
    }
    for (int fd : raw) ::close(fd);
    if (ready[0] < 0 || ready[1] < 0) {
        setErr(err, "fcntl(F_DUPFD_CLOEXEC)", dupErr);
        if (ready[0] >= 0) ::close(ready[0]);
        if (ready[1] >= 0) ::close(ready[1]);
        return false;
    }

    const pid_t child = ::fork();
    if (child < 0) {
        setErr(err, "fork");
        ::close(ready[0]);
        ::close(ready[1]);
        return false;
    }
    if (child == 0) {
        ::close(ready[0]);
        ::setsid();
        // First tty opened by a session leader without O_NOCTTY becomes the
        // controlling terminal.
        const int slave = ::open(slaveName, O_RDWR);
        if (slave < 0) ::_exit(127);
        if (::dup2(slave, 0) < 0 || ::dup2(slave, 1) < 0 ||
            ::dup2(slave, 2) < 0) {
            ::_exit(127);
        }
        if (slave > 2) ::close(slave);
        if (master > 2) ::close(master);
        if (cwdOk) ::chdir(cwd.c_str());
        const char readyByte = 1;
        ssize_t ignored = ::write(ready[1], &readyByte, 1);
        (void)ignored;
        ::execve(exePath.c_str(), argv.data(), envp.data());
        // exec failed: tell the parent instead of silently leaving it with a
        // dead session. Byte 2 cannot be confused with the readiness byte.
        const char failByte = 2;
        ignored = ::write(ready[1], &failByte, 1);
        (void)ignored;
        ::_exit(127);
    }

    ::close(ready[1]);
    struct pollfd pfd {ready[0], POLLIN, 0};
    int polled;
    do {
        polled = ::poll(&pfd, 1, 200);
    } while (polled < 0 && errno == EINTR);
    if (polled <= 0) {
        if (err) {
            *err = polled == 0
                       ? "child did not signal readiness before exec"
                       : std::string("poll(readiness): ") +
                             std::strerror(errno);
        }
        ::close(ready[0]);
        killAndReapChild(child);
        return false;
    }

    char message = 0;
    ssize_t n;
    do {
        n = ::read(ready[0], &message, 1);
    } while (n < 0 && errno == EINTR);
    if (n != 1 || message != 1) {
        if (err) {
            *err = n == 0
                       ? "child exited before signalling readiness"
                       : "child readiness read failed: " +
                             std::string(std::strerror(errno));
        }
        ::close(ready[0]);
        killAndReapChild(child);
        return false;
    }

    // The child reached exec: EOF now means execve() succeeded, a second byte
    // means it failed (the child then exits 127 on its own).
    struct pollfd execPfd {ready[0], POLLIN, 0};
    int execPolled;
    do {
        execPolled = ::poll(&execPfd, 1, 200);
    } while (execPolled < 0 && errno == EINTR);
    char execMessage = 0;
    ssize_t execRead = 0;
    if (execPolled > 0) {
        do {
            execRead = ::read(ready[0], &execMessage, 1);
        } while (execRead < 0 && errno == EINTR);
    }
    ::close(ready[0]);
    if (execPolled <= 0 || execRead != 0) {
        if (err) {
            if (execRead == 1 && execMessage == 2) {
                *err = "execve(" + exePath + ") failed in the child";
            } else if (execPolled == 0) {
                *err = "timed out waiting for exec in the child";
            } else {
                *err = "exec readiness read failed";
            }
        }
        killAndReapChild(child);
        return false;
    }

    // The slave is open now, so Darwin keeps this winsize (it drops one set
    // while the slave is still closed).
    (void)applyWinsize(master, cols, rows);

    *pid = child;
    return true;
}

}  // namespace

Pty::~Pty() { terminate(); }

bool Pty::spawn(const PtyOptions& options, std::string* err) {
    if (master_ >= 0) {
        if (err) *err = "pty is already open";
        return false;
    }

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

    std::string cwd = options.cwd;
    if (cwd.empty()) cwd = envValue("HOME");
    const bool cwdOk = isDirectory(cwd);

    std::vector<char*> argv = toArgv(args);
    std::vector<char*> envp = toArgv(envStore);

    pid_t pid = -1;
    bool ok = false;
    bool posixAttempted = false;
#if defined(PT_USE_POSIX_SPAWN)
    bool usePosix = true;
#if !defined(PT_HAVE_SPAWN_CHDIR)
    // Without a chdir file action the requested cwd cannot be honoured.
    if (!cwd.empty()) usePosix = false;
#endif
    if (usePosix) {
        posixAttempted = true;
        // The slave is not open yet, but Linux keeps the winsize on the pty.
        applyWinsize(master, cols, rows);
        ok = spawnPosix(master, slaveName, shell, argv, envp, cwd, &pid, err);
    }
#endif
    if (!ok && !posixAttempted) {
        // posix_spawn cannot express this request (old libc or no SETSID).
        // Resolve the shell in the parent so the child can use execve().
        const std::string exePath = resolveExecutable(shell, envStore);
        if (exePath.empty()) {
            if (err) *err = "shell not found on PATH: " + shell;
            ::close(master);
            return false;
        }
        ok = spawnFork(master, slaveName, exePath, argv, envp, cwd, cwdOk,
                       cols, rows, &pid, err);
    }
    if (!ok) {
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
    // The child is reaped via tryReap()/terminate(); blocking here would
    // freeze the UI.
}

void Pty::terminate() {
    if (master_ >= 0) {
        ::close(master_);
        master_ = -1;
    }

    const int pid = pid_;
    if (pid <= 0) return;

    // The child is a session/process-group leader (spawn uses setsid), so the
    // negative pid reaches foreground jobs such as a running `sleep` too.
    ::kill(-pid, SIGHUP);
    ::kill(pid, SIGHUP);

    constexpr int kGraceMs = 150;
    constexpr int kKillReapMs = 200;
    constexpr int kStepMs = 10;
    bool reaped = false;
    for (int waited = 0;; waited += kStepMs) {
        int status = 0;
        const pid_t r = ::waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            reaped = true;
            break;
        }
        if (r < 0) {
            if (errno == EINTR) continue;
            if (errno == ECHILD) reaped = true;  // someone already reaped it
            break;
        }
        if (waited >= kGraceMs) break;
        pollMs(kStepMs);
    }

    if (!reaped) {
        ::kill(-pid, SIGKILL);
        ::kill(pid, SIGKILL);
        int status = 0;
        for (int waited = 0; waited <= kKillReapMs; waited += kStepMs) {
            const pid_t r = ::waitpid(pid, &status, WNOHANG);
            if (r == pid) break;
            if (r < 0) {
                if (errno == EINTR) continue;
                break;  // ECHILD: already gone
            }
            pollMs(kStepMs);
        }
    }
    pid_ = -1;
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
    int status = 0;
    const pid_t r = ::waitpid(pid_, &status, WNOHANG);
    if (r == 0) return -1;   // still running
    if (r < 0) return -1;    // EINTR or ECHILD: nothing to report yet
    pid_ = -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return -1;
}

}  // namespace pt
