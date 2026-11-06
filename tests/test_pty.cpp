// PTY spawn/terminate behaviour: controlling terminal, readiness, exit
// status, non-blocking teardown and child reaping.
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "term/ChildReaper.h"
#include "term/Pty.h"

using namespace pt;

extern char** environ;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,   \
                         __LINE__, #cond);                                \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

constexpr const char* kClosedStdioEnv = "POPTERM_PTY_TEST_CLOSED_STDIO";

PtyOptions exitOptions(const char* command) {
    PtyOptions options;
    options.shell = "/bin/sh";
    options.args = {"-c", command};
    options.cols = 40;
    options.rows = 10;
    return options;
}

std::vector<char*> toArgv(std::vector<std::string>& storage) {
    std::vector<char*> argv;
    argv.reserve(storage.size() + 1);
    for (std::string& s : storage) argv.push_back(s.data());
    argv.push_back(nullptr);
    return argv;
}

std::string selfPath() {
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

// Adapts Result<void> to the bool+message shape used by the checks below.
bool spawnOk(Pty& pty, const PtyOptions& options, std::string* err) {
    auto result = pty.spawn(options);
    if (!result) {
        if (err) *err = result.error().message;
        return false;
    }
    if (err) err->clear();
    return true;
}

bool waitForReap(Pty& pty, int* status, int timeoutMs) {
    for (int waited = 0; waited < timeoutMs; waited += 5) {
        const int code = pty.tryReap();
        if (code >= 0) {
            *status = code;
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

// Waits for the reaper to collect `pid`. Does not call waitpid(), so the
// status stays available to the reaper's bookkeeping.
bool waitForReapedPid(int pid, int timeoutMs) {
    for (int waited = 0; waited < timeoutMs; waited += 5) {
        if (ChildReaper::instance().takeStatus(pid) >= 0) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

bool readUntil(Pty& pty, std::string_view needle, int timeoutMs) {
    const int fd = pty.fd();
    if (fd < 0) return false;
    std::string out;
    char buffer[4096];
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        struct pollfd pfd {fd, POLLIN, 0};
        const int r = ::poll(&pfd, 1, 50);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) continue;
        if ((pfd.revents & (POLLIN | POLLHUP | POLLERR)) == 0) continue;
        for (;;) {
            const ssize_t n = ::read(fd, buffer, sizeof(buffer));
            if (n > 0) {
                out.append(buffer, static_cast<size_t>(n));
                if (out.find(needle) != std::string::npos) return true;
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        if (out.find(needle) != std::string::npos) return true;
        if (pfd.revents & POLLHUP) return false;
    }
    return false;
}

void testExitStatus() {
    Pty pty;
    std::string err;
    CHECK(spawnOk(pty, exitOptions("exit 7"), &err));
    CHECK(err.empty());
    CHECK(pty.fd() >= 0);
    CHECK(pty.pid() > 0);

    int status = -1;
    CHECK(waitForReap(pty, &status, 3000));
    CHECK(status == 7);
    CHECK(pty.pid() == -1);
}

// The IoThread hangup callback reports the real status by reaping once, now
// that the per-frame tryReap() loop is gone. The status must still be
// available after the pty has reported hangup.
void testExitStatusAvailableAfterHangup() {
    Pty pty;
    std::string err;
    CHECK(spawnOk(pty, exitOptions("printf hello; exit 9"), &err));
    CHECK(err.empty());
    const int fd = pty.fd();
    CHECK(fd >= 0);

    bool hungUp = false;
    char buffer[256];
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(3000);
    while (!hungUp && std::chrono::steady_clock::now() < deadline) {
        struct pollfd pfd {fd, POLLIN, 0};
        const int r = ::poll(&pfd, 1, 50);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) continue;
        if ((pfd.revents & (POLLIN | POLLHUP | POLLERR)) == 0) continue;
        for (;;) {
            const ssize_t n = ::read(fd, buffer, sizeof(buffer));
            if (n > 0) continue;
            if (n < 0 && errno == EINTR) continue;
            // 0 = EOF; EIO is how a Darwin pty master reports the peer going
            // away once its buffer is empty.
            if (n == 0 || (n < 0 && errno == EIO)) hungUp = true;
            break;  // EAGAIN: wait for the next poll
        }
    }
    CHECK(hungUp);

    int status = -1;
    CHECK(waitForReap(pty, &status, 1000));
    CHECK(status == 9);
}

// The helper must setsid() before opening the slave: /dev/tty is only
// available with a controlling terminal, and that is what job control and
// shell signal generation depend on.
void testControllingTerminal() {
    Pty pty;
    std::string err;
    CHECK(spawnOk(pty, exitOptions("exec 3</dev/tty && printf ctty-ok"), &err));
    CHECK(err.empty());
    CHECK(readUntil(pty, "ctty-ok", 3000));

    int status = -1;
    CHECK(waitForReap(pty, &status, 2000));
    CHECK(status == 0);
    pty.terminate();
}

// A bare shell name must resolve against the effective (overridden) PATH, not
// the launcher's environment: glibc's posix_spawnp uses the caller's PATH.
void testEnvPathResolvesShell() {
    char tmpl[] = "/tmp/popterm-path-XXXXXX";
    char* dir = ::mkdtemp(tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;

    const std::string script = std::string(dir) + "/popterm-fake-shell";
    FILE* file = std::fopen(script.c_str(), "w");
    CHECK(file != nullptr);
    if (file) {
        std::fputs("#!/bin/sh\nprintf env-path-ok\n", file);
        std::fclose(file);
        CHECK(::chmod(script.c_str(), 0755) == 0);
    }

    PtyOptions options;
    options.shell = "popterm-fake-shell";
    options.env = {"PATH=" + std::string(dir) + ":/usr/bin:/bin"};
    options.cols = 40;
    options.rows = 10;

    Pty pty;
    std::string err;
    CHECK(spawnOk(pty, options, &err));
    CHECK(err.empty());
    CHECK(readUntil(pty, "env-path-ok", 3000));

    int status = -1;
    CHECK(waitForReap(pty, &status, 2000));
    CHECK(status == 0);
    pty.terminate();

    ::unlink(script.c_str());
    ::rmdir(dir);
}

// The UI thread must never wait for the 150 ms HUP grace: a shell that
// ignores SIGHUP is SIGKILLed by the reaper after terminate() already
// returned.
void testTerminateDoesNotBlock() {
    Pty pty;
    std::string err;
    CHECK(spawnOk(pty, exitOptions("trap '' HUP; echo ready; exec sleep 30"),
                    &err));
    CHECK(err.empty());
    CHECK(readUntil(pty, "ready", 2000));
    const int pid = pty.pid();
    CHECK(pid > 0);

    const auto start = std::chrono::steady_clock::now();
    pty.terminate();
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start)
            .count();

    CHECK(elapsedMs < 50);
    CHECK(pty.pid() == -1);
    CHECK(pty.fd() == -1);
    CHECK(waitForReapedPid(pid, 3000));
}

void testTerminateAfterExit() {
    Pty pty;
    std::string err;
    CHECK(spawnOk(pty, exitOptions("exit 0"), &err));
    const int pid = pty.pid();
    CHECK(pid > 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    const auto start = std::chrono::steady_clock::now();
    pty.terminate();
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start)
            .count();
    CHECK(elapsedMs < 50);
    CHECK(pty.pid() == -1);

    // Either terminate() consumed the status (child already reaped) or the
    // reaper does; both leave no waitable child behind.
    bool gone = false;
    for (int waited = 0; waited < 2000; waited += 5) {
        int status = 0;
        errno = 0;
        const pid_t r = ::waitpid(pid, &status, WNOHANG);
        if (r == pid || (r < 0 && errno == ECHILD)) {
            gone = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(gone);
}

// Re-exec the test binary with stdio closed. spawn() must still work: pipe()
// would otherwise hand the helper's readiness pipe fd 0/1, which the slave
// redirect overwrites.
bool runClosedStdioCheck() {
    Pty pty;
    std::string err;
    const bool spawned = spawnOk(pty, exitOptions("exit 5"), &err);
    int status = -1;
    const bool reaped = spawned && waitForReap(pty, &status, 3000);
    pty.terminate();
    return spawned && reaped && status == 5;
}

void testSpawnWithClosedStdio() {
    const std::string self = selfPath();
    CHECK(!self.empty());
    if (self.empty()) return;

    std::vector<std::string> env;
    const std::string marker = std::string(kClosedStdioEnv) + "=";
    for (char** entry = environ; entry && *entry; ++entry) {
        if (std::string_view(*entry).rfind(marker, 0) == 0) continue;
        env.emplace_back(*entry);
    }
    env.emplace_back(marker + "1");
    std::vector<char*> envp = toArgv(env);
    std::vector<std::string> args = {self};
    std::vector<char*> argv = toArgv(args);

    pid_t pid = 0;
    const int rc = ::posix_spawn(&pid, self.c_str(), nullptr, nullptr,
                                 argv.data(), envp.data());
    CHECK(rc == 0);
    if (rc != 0) return;

    int code = -1;
    for (int waited = 0; waited < 5000; waited += 5) {
        code = ChildReaper::instance().takeStatus(pid);
        if (code >= 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(code == 0);
}

void testFailedExecLeavesNoChild() {
    Pty pty;
    std::string err;
    PtyOptions options;
    options.shell = "/nonexistent/popterm-test-shell";
    const bool ok = spawnOk(pty, options, &err);
    CHECK(!ok);
    CHECK(!err.empty());
    CHECK(pty.fd() == -1);
    CHECK(pty.pid() <= 0);

    // Whatever the failure path did, it must not leave a child behind.
    int status = 0;
    errno = 0;
    const pid_t r = ::waitpid(-1, &status, WNOHANG);
    CHECK(r == -1);
    CHECK(errno == ECHILD);
}

void testMissingShellIsRejected() {
    Pty pty;
    std::string err;
    PtyOptions options;
    options.shell = "popterm-no-such-shell-on-path";
    const bool ok = spawnOk(pty, options, &err);
    CHECK(!ok);
    CHECK(!err.empty());
    CHECK(pty.fd() == -1);
}

// A binary that links Pty but forgets to dispatch --pty-helper would recurse
// (helper re-executes the binary, which spawns another helper, ...) until the
// process table is exhausted. The guard env var must turn that into one clear
// spawn failure instead.
void testHelperRecursionGuard() {
    setenv("POPTERM_PTY_HELPER_DEPTH", "1", 1);
    Pty pty;
    std::string err;
    PtyOptions options;
    options.shell = "/bin/sh";
    options.args = {"-c", "true"};
    const bool ok = spawnOk(pty, options, &err);
    unsetenv("POPTERM_PTY_HELPER_DEPTH");
    CHECK(!ok);
    CHECK(err.find("recursion") != std::string::npos);
    CHECK(pty.fd() == -1);
}

// The helper's guard must not leak into the shell: a popterm launched from
// inside this terminal would then refuse to spawn its own shells.
void testShellDoesNotInheritHelperGuard() {
    Pty pty;
    std::string err;
    PtyOptions options;
    options.shell = "/bin/sh";
    options.args = {"-c",
                    "if [ -n \"$POPTERM_PTY_HELPER_DEPTH\" ]; "
                    "then echo BAD; else echo GOOD; fi"};
    CHECK(spawnOk(pty, options, &err));
    CHECK(readUntil(pty, "GOOD", 2000));
    pty.terminate();
}

}  // namespace

int main(int argc, char** argv) {
    // Any binary that links Pty must dispatch the spawn helper: the helper is
    // this same executable re-executed to acquire a controlling terminal.
    if (isPtyHelperInvocation(argc, argv)) return runPtyHelper(argc, argv);

    // This process re-executes itself for the closed-stdio case.
    if (std::getenv(kClosedStdioEnv) != nullptr) {
        ::close(STDIN_FILENO);
        ::close(STDOUT_FILENO);
        ::close(STDERR_FILENO);
        return runClosedStdioCheck() ? 0 : 1;
    }

    // Every shell this test spawns is reaped by the shared reaper thread.
    ChildReaper::instance().start();

    testExitStatus();
    testExitStatusAvailableAfterHangup();
    testControllingTerminal();
    testEnvPathResolvesShell();
    testTerminateDoesNotBlock();
    testTerminateAfterExit();
    testSpawnWithClosedStdio();
    testFailedExecLeavesNoChild();
    testMissingShellIsRejected();
    testHelperRecursionGuard();
    testShellDoesNotInheritHelperGuard();

    if (gFailures != 0) {
        std::fprintf(stderr, "%d pty check(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("pty: all checks passed\n");
    return EXIT_SUCCESS;
}
