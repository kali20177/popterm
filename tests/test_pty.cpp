// PTY spawn/terminate behaviour: readiness, exit status and child reaping.
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "term/Pty.h"

using namespace pt;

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

PtyOptions exitOptions(const char* command) {
    PtyOptions options;
    options.shell = "/bin/sh";
    options.args = {"-c", command};
    options.cols = 40;
    options.rows = 10;
    return options;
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

void testExitStatus() {
    Pty pty;
    std::string err;
    CHECK(pty.spawn(exitOptions("exit 7"), &err));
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
    CHECK(pty.spawn(exitOptions("printf hello; exit 9"), &err));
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

void testTerminateReapsSleepingShell() {
    Pty pty;
    std::string err;
    CHECK(pty.spawn(exitOptions("sleep 60"), &err));
    CHECK(err.empty());
    const int pid = pty.pid();
    CHECK(pid > 0);

    const auto start = std::chrono::steady_clock::now();
    pty.terminate();
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start)
            .count();

    // 150 ms HUP grace + 200 ms SIGKILL reap, with scheduling headroom.
    CHECK(elapsedMs <= 1200);
    CHECK(pty.pid() == -1);
    CHECK(pty.fd() == -1);

    // terminate() must have waited for the child, not left a zombie.
    int status = 0;
    errno = 0;
    const pid_t r = ::waitpid(pid, &status, WNOHANG);
    CHECK(r == -1);
    CHECK(errno == ECHILD);
}

void testTerminateAfterExit() {
    Pty pty;
    std::string err;
    CHECK(pty.spawn(exitOptions("exit 0"), &err));
    const int pid = pty.pid();
    CHECK(pid > 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    const auto start = std::chrono::steady_clock::now();
    pty.terminate();
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start)
            .count();
    CHECK(elapsedMs < 1000);
    CHECK(pty.pid() == -1);

    int status = 0;
    errno = 0;
    CHECK(::waitpid(pid, &status, WNOHANG) == -1);
    CHECK(errno == ECHILD);
}

// spawn() must still work when stdio was closed before launch: pipe() would
// otherwise hand the readiness pipe fd 0/1, which the child's stdio redirect
// overwrites.
void testSpawnWithClosedStdio() {
    int report[2] = {-1, -1};
    CHECK(::pipe(report) == 0);

    const pid_t child = ::fork();
    CHECK(child >= 0);
    if (child == 0) {
        ::close(report[0]);
        ::close(STDIN_FILENO);
        ::close(STDOUT_FILENO);
        ::close(STDERR_FILENO);

        Pty pty;
        std::string err;
        const bool spawned = pty.spawn(exitOptions("exit 5"), &err);
        int status = -1;
        const bool reaped = spawned && waitForReap(pty, &status, 3000);
        const char message[2] = {
            static_cast<char>(spawned ? 1 : 0),
            static_cast<char>(reaped && status == 5 ? 1 : 0)};
        const ssize_t ignored = ::write(report[1], message, sizeof(message));
        (void)ignored;
        pty.terminate();
        ::_exit(0);
    }

    ::close(report[1]);
    char message[2] = {0, 0};
    const ssize_t n = ::read(report[0], message, sizeof(message));
    ::close(report[0]);
    int status = 0;
    ::waitpid(child, &status, 0);

    CHECK(n == 2);
    CHECK(message[0] == 1);  // spawn succeeded with stdio closed
    CHECK(message[1] == 1);  // the shell ran and was reaped with status 5
}

void testFailedExecLeavesNoChild() {    Pty pty;
    std::string err;
    PtyOptions options;
    options.shell = "/nonexistent/popterm-test-shell";
    const bool ok = pty.spawn(options, &err);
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
    const bool ok = pty.spawn(options, &err);
    CHECK(!ok);
    CHECK(!err.empty());
    CHECK(pty.fd() == -1);
}

}  // namespace

int main() {
    testExitStatus();
    testExitStatusAvailableAfterHangup();
    testTerminateReapsSleepingShell();
    testTerminateAfterExit();
    testSpawnWithClosedStdio();
    testFailedExecLeavesNoChild();
    testMissingShellIsRejected();

    if (gFailures != 0) {
        std::fprintf(stderr, "%d pty check(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("pty: all checks passed\n");
    return EXIT_SUCCESS;
}
