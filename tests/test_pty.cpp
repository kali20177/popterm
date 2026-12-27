// glibc exposes cfmakeraw() under _DEFAULT_SOURCE.
#if defined(__linux__) && !defined(_DEFAULT_SOURCE)
#define _DEFAULT_SOURCE 1
#endif

// PTY spawn/terminate behaviour: controlling terminal, readiness, exit
// status, non-blocking teardown and child reaping.
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "term/ChildReaper.h"
#include "term/Pty.h"
#include "term/WriteQueue.h"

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

// --- WriteQueue: deterministic backpressure paths, no real fd ---------------

void testWriteQueuePartialWritesAndEagain() {
    WriteQueue queue(32);
    CHECK(queue.empty());
    CHECK(queue.capacity() == 32);
    CHECK(queue.append("") == 0);
    CHECK(queue.empty());
    CHECK(queue.append("abcdef") == 0);
    CHECK(queue.pending() == 6);
    CHECK(queue.front() == "abcdef");

    std::string out;
    size_t budget = 2;
    auto writer = [&out, &budget](std::string_view chunk) -> ssize_t {
        if (budget == 0) return -EAGAIN;
        const size_t n = std::min(chunk.size(), budget);
        out.append(chunk.substr(0, n));
        budget -= n;
        return static_cast<ssize_t>(n);
    };

    int error = -1;
    CHECK(queue.flush(writer, &error) == 2);
    CHECK(error == 0);
    CHECK(out == "ab");
    CHECK(queue.pending() == 4);
    CHECK(queue.front() == "cdef");

    // A zero-length would-block must not consume anything.
    CHECK(queue.flush([](std::string_view) -> ssize_t { return 0; },
                      &error) == 0);
    CHECK(error == 0);
    CHECK(queue.pending() == 4);

    budget = 100;
    CHECK(queue.flush(writer, &error) == 4);
    CHECK(out == "abcdef");
    CHECK(queue.empty());
}

void testWriteQueueRetriesEintrAndClearsOnHardError() {
    WriteQueue queue;
    CHECK(queue.append("xy") == 0);
    int calls = 0;
    std::string out;
    auto writer = [&](std::string_view chunk) -> ssize_t {
        if (calls++ == 0) return -EINTR;
        out.append(chunk);
        return static_cast<ssize_t>(chunk.size());
    };
    int error = 0;
    CHECK(queue.flush(writer, &error) == 2);
    CHECK(error == 0);
    CHECK(out == "xy");
    CHECK(queue.empty());

    CHECK(queue.append("abc") == 0);
    error = 0;
    CHECK(queue.flush([](std::string_view) -> ssize_t { return -EIO; },
                      &error) == 0);
    CHECK(error == EIO);
    CHECK(queue.empty());
    CHECK(queue.front().empty());
}

void testWriteQueueCapDropsNewestBytes() {
    WriteQueue queue(8);
    CHECK(queue.append("12345678") == 0);
    CHECK(queue.append("9") == 1);
    CHECK(queue.pending() == 8);
    CHECK(queue.front() == "12345678");

    // A second append while full drops everything offered, not the old bytes.
    CHECK(queue.append("abc") == 3);
    CHECK(queue.pending() == 8);
    CHECK(queue.front() == "12345678");

    std::string out;
    CHECK(queue.flush([&out](std::string_view chunk) -> ssize_t {
              out.append(chunk);
              return static_cast<ssize_t>(chunk.size());
          }) == 8);
    CHECK(out == "12345678");
    CHECK(queue.empty());
}

void testWriteQueueCompactsConsumedPrefix() {
    WriteQueue queue(16);
    CHECK(queue.append("abcdef") == 0);

    std::string out;
    size_t budget = 4;
    auto writer = [&out, &budget](std::string_view chunk) -> ssize_t {
        if (budget == 0) return -EAGAIN;
        const size_t n = std::min(chunk.size(), budget);
        out.append(chunk.substr(0, n));
        budget -= n;
        return static_cast<ssize_t>(n);
    };
    CHECK(queue.flush(writer) == 4);
    CHECK(out == "abcd");
    CHECK(queue.front() == "ef");

    // 6-byte buffer + 14-byte append exceeds the 16-byte cap, so append must
    // compact the 4 consumed bytes first and keep all 14 new bytes.
    CHECK(queue.append("ghijklmnopqrst") == 0);
    CHECK(queue.pending() == 16);
    CHECK(queue.front() == "efghijklmnopqrst");

    CHECK(queue.flush([&out](std::string_view chunk) -> ssize_t {
              out.append(chunk);
              return static_cast<ssize_t>(chunk.size());
          }) == 16);
    CHECK(out == "abcdefghijklmnopqrst");
}

// A moved-from queue must stay usable: the move transfers the pending tail
// and resets the source offset, so pending()/front() on the source do not
// underflow or throw.
void testWriteQueueMoveResetsSource() {
    WriteQueue source(32);
    CHECK(source.append("abcdef") == 0);

    // Consume a prefix so offset_ != 0 at move time.
    std::string out;
    size_t budget = 2;
    auto writer = [&out, &budget](std::string_view chunk) -> ssize_t {
        if (budget == 0) return -EAGAIN;
        const size_t n = std::min(chunk.size(), budget);
        out.append(chunk.substr(0, n));
        budget -= n;
        return static_cast<ssize_t>(n);
    };
    CHECK(source.flush(writer) == 2);
    CHECK(out == "ab");
    CHECK(source.pending() == 4);

    WriteQueue moved(std::move(source));
    CHECK(moved.pending() == 4);
    CHECK(moved.front() == "cdef");
    CHECK(source.pending() == 0);
    CHECK(source.empty());
    CHECK(source.front().empty());
    // The source is still a working queue.
    CHECK(source.append("x") == 0);
    CHECK(source.front() == "x");

    // Move assignment behaves the same and replaces the destination's tail.
    WriteQueue target(8);
    CHECK(target.append("old") == 0);
    target = std::move(moved);
    CHECK(target.pending() == 4);
    CHECK(target.front() == "cdef");
    CHECK(moved.pending() == 0);
    CHECK(moved.empty());
    CHECK(moved.front().empty());
}

// --- Pty write backpressure over a real master ------------------------------

std::string makePayload(size_t size) {
    std::string payload(size, '\0');
    for (size_t i = 0; i < size; ++i) {
        payload[i] = static_cast<char>('a' + (i % 26));
    }
    return payload;
}

bool readFile(const std::string& path, std::string* out) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) return false;
    char buffer[8192];
    size_t n = 0;
    while ((n = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        out->append(buffer, n);
    }
    const bool ok = std::ferror(file) == 0;
    std::fclose(file);
    return ok;
}

std::string readLogFile(int fd) {
    if (::lseek(fd, 0, SEEK_SET) < 0) return {};
    std::string out;
    char buffer[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buffer, sizeof(buffer));
        if (n > 0) {
            out.append(buffer, static_cast<size_t>(n));
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    return out;
}

size_t countOccurrences(std::string_view haystack, std::string_view needle) {
    size_t count = 0;
    for (size_t pos = haystack.find(needle); pos != std::string_view::npos;
         pos = haystack.find(needle, pos + needle.size())) {
        ++count;
    }
    return count;
}

// A child that does not read fills the kernel pty buffer; the tail must land
// in Pty's queue. Once the child starts reading, flushing until empty must
// deliver every byte in order.
void testWriteBackpressureIsLossless() {
    char tmpl[] = "/tmp/popterm-write-XXXXXX";
    char* dir = ::mkdtemp(tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string path = std::string(dir) + "/payload.bin";

    constexpr size_t kPayloadSize = 768 * 1024;
    const std::string payload = makePayload(kPayloadSize);
    // stty raw first: the payload has no newlines and would otherwise be
    // mangled (or rejected past MAX_CANON) by the line discipline.
    const std::string command =
        "stty raw -echo; printf ready; sleep 1; head -c " +
        std::to_string(kPayloadSize) + " > '" + path + "'; printf done";

    Pty pty;
    std::string err;
    CHECK(spawnOk(pty, exitOptions(command.c_str()), &err));
    CHECK(err.empty());
    if (!err.empty()) {
        pty.terminate();
        ::rmdir(dir);
        return;
    }
    CHECK(readUntil(pty, "ready", 3000));

    // Some CI images have been seen where the shell's `stty raw` does not
    // take effect, leaving the line discipline in canonical mode: head then
    // waits for a newline and never drains the payload. The parent owns the
    // master, so force raw mode on the pty pair directly.
    struct termios tio {};
    CHECK(::tcgetattr(pty.fd(), &tio) == 0);
    ::cfmakeraw(&tio);
    CHECK(::tcsetattr(pty.fd(), TCSANOW, &tio) == 0);
    struct termios after {};
    CHECK(::tcgetattr(pty.fd(), &after) == 0);
    CHECK((after.c_lflag & ICANON) == 0);
    CHECK((after.c_lflag & ECHO) == 0);

    size_t offset = 0;
    bool sawPending = false;
    bool allAccepted = true;
    constexpr size_t kChunk = 16 * 1024;
    while (offset < payload.size()) {
        const size_t n = std::min(kChunk, payload.size() - offset);
        if (!pty.write(std::string_view(payload).substr(offset, n))) {
            allAccepted = false;
        }
        offset += n;
        if (pty.hasPendingWrites()) sawPending = true;
        (void)pty.flushPending();
    }
    CHECK(allAccepted);
    CHECK(sawPending);
    CHECK(pty.droppedWriteBytes() == 0);

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(30000);
    while (!pty.flushPending() &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (pty.hasPendingWrites()) {
        std::fprintf(stderr, "backpressure: child=%d fg=%d sid=%d\n",
                     pty.pid(), ::tcgetpgrp(pty.fd()), ::getsid(pty.pid()));
        std::string ps = "ps -ax -o pid,ppid,pgid,state,command | awk '$3 == " +
                         std::to_string(pty.pid()) + "'";
        (void)::system(ps.c_str());
        struct stat fileStat {};
        if (::stat(path.c_str(), &fileStat) == 0) {
            std::fprintf(stderr, "backpressure: file bytes=%lld\n",
                         static_cast<long long>(fileStat.st_size));
        } else {
            std::fprintf(stderr, "backpressure: file stat errno=%d\n", errno);
        }
        char drain[512];
        size_t drained = 0;
        for (;;) {
            const ssize_t n = ::read(pty.fd(), drain, sizeof drain);
            if (n > 0) {
                if (drained < 1200) {
                    const size_t take = std::min<size_t>(
                        static_cast<size_t>(n), 1200 - drained);
                    std::fwrite(drain, 1, take, stderr);
                    drained += take;
                }
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            break;
        }
        std::fprintf(stderr, "\nbackpressure: drained %zu bytes\n", drained);
        int state = 0;
        const pid_t waited = ::waitpid(pty.pid(), &state, WNOHANG | WUNTRACED);
        if (waited == pty.pid() && WIFSTOPPED(state)) {
            std::fprintf(stderr, "backpressure: child stopped by signal %d\n",
                         WSTOPSIG(state));
        } else if (waited == pty.pid() && WIFSIGNALED(state)) {
            std::fprintf(stderr, "backpressure: child killed by signal %d\n",
                         WTERMSIG(state));
        } else if (waited == pty.pid() && WIFEXITED(state)) {
            std::fprintf(stderr, "backpressure: child exited %d\n",
                         WEXITSTATUS(state));
        } else {
            std::fprintf(stderr,
                         "backpressure: child state waitpid=%d errno=%d\n",
                         static_cast<int>(waited), errno);
        }
    }
    CHECK(!pty.hasPendingWrites());
    CHECK(readUntil(pty, "done", 15000));

    std::string got;
    CHECK(readFile(path, &got));
    CHECK(got.size() == payload.size());
    CHECK(got == payload);

    int status = -1;
    CHECK(waitForReap(pty, &status, 10000));
    CHECK(status == 0);
    pty.terminate();

    ::unlink(path.c_str());
    ::rmdir(dir);
}

// Overflow is explicit backpressure: bytes are dropped, but the queue stays
// at its cap and exactly one warning is logged for the episode.
void testWriteQueueOverflowLogsOnce() {
    char tmpl[] = "/tmp/popterm-writelog-XXXXXX";
    const int logFd = ::mkstemp(tmpl);
    CHECK(logFd >= 0);
    if (logFd < 0) return;

    Pty pty;
    std::string err;
    // raw mode keeps the tty layer from discarding canonical input past
    // MAX_CANON instead of applying backpressure to the master. Wait for it
    // before writing: the shell starts after spawn() already returned.
    CHECK(spawnOk(pty, exitOptions("stty raw -echo; printf ready; exec sleep 30"),
                  &err));
    CHECK(err.empty());
    if (!err.empty()) {
        pty.terminate();
        ::close(logFd);
        ::unlink(tmpl);
        return;
    }
    CHECK(readUntil(pty, "ready", 3000));

    const int savedErr = ::dup(STDERR_FILENO);
    CHECK(savedErr >= 0);
    if (savedErr < 0) {
        pty.terminate();
        ::close(logFd);
        ::unlink(tmpl);
        return;
    }
    CHECK(::dup2(logFd, STDERR_FILENO) >= 0);

    const std::string payload(2048 * 1024, 'x');  // > the 1 MiB cap
    size_t offset = 0;
    constexpr size_t kChunk = 64 * 1024;
    bool rejected = false;
    while (offset < payload.size()) {
        const size_t n = std::min(kChunk, payload.size() - offset);
        if (!pty.write(std::string_view(payload).substr(offset, n))) {
            rejected = true;
        }
        offset += n;
    }

    CHECK(::dup2(savedErr, STDERR_FILENO) >= 0);
    ::close(savedErr);

    CHECK(rejected);
    CHECK(pty.droppedWriteBytes() > 0);
    CHECK(pty.pendingWriteBytes() <= Pty::kWriteQueueCapacity);

    const std::string log = readLogFile(logFd);
    CHECK(log.find("input queue full") != std::string::npos);
    CHECK(countOccurrences(log, "input queue full") == 1);

    pty.terminate();
    ::close(logFd);
    ::unlink(tmpl);
}

void testWriteAfterCloseIsRejected() {
    Pty pty;
    CHECK(pty.flushPending());  // empty queue: no syscall, no fd needed
    CHECK(!pty.write("x"));
    CHECK(pty.pendingWriteBytes() == 0);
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
    CHECK(::tcgetpgrp(pty.fd()) == pty.pid());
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

// ~Pty() must perform the same handoff as terminate(): the destructor is the
// backstop for a session that never called close(), so it cannot degrade to
// closing the master and leaving a HUP-ignoring shell behind.
void testDestructorTerminatesChild() {
    int pid = -1;
    {
        Pty pty;
        std::string err;
        CHECK(spawnOk(pty,
                      exitOptions("trap '' HUP; echo ready; exec sleep 30"),
                      &err));
        CHECK(err.empty());
        if (!err.empty()) return;
        CHECK(readUntil(pty, "ready", 2000));
        pid = pty.pid();
        CHECK(pid > 0);
    }
    // The destructor handed the child to the reaper, which signals and reaps.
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

// The readiness and exec waits share one deadline. Pin the arithmetic without
// depending on a real 400 ms hang: once the budget is spent the remainder is
// 0, which poll() treats as a non-blocking check rather than another sleep.
void testSpawnBudgetDeadlineMath() {
    using clock = std::chrono::steady_clock;
    // 400 ms keeps a healthy helper (~4 ms, but slower on a loaded machine)
    // safe while staying well below the old two-independent-500 ms worst case.
    CHECK(kSpawnBudgetMs == 400);

    const auto start = clock::now();
    const auto budget = std::chrono::milliseconds(kSpawnBudgetMs);

    CHECK(remainingSpawnMs(start + budget, start) == kSpawnBudgetMs);
    CHECK(remainingSpawnMs(start + std::chrono::milliseconds(100), start) ==
          100);

    // A passed deadline never yields a positive wait.
    CHECK(remainingSpawnMs(start, start) == 0);
    CHECK(remainingSpawnMs(start, start + std::chrono::milliseconds(1)) == 0);

    // Sub-millisecond remainders truncate to 0: the last poll cannot sleep.
    CHECK(remainingSpawnMs(start + std::chrono::microseconds(999), start) == 0);

    // The second wait only sees what the first left: spending 120 ms of the
    // budget leaves budget - 120 for the exec wait.
    const auto afterReady = start + std::chrono::milliseconds(120);
    CHECK(remainingSpawnMs(start + budget, afterReady) ==
          kSpawnBudgetMs - 120);
}

void testFailedExecLeavesNoChild() {
    // The shell path exists and is executable, but execve() still fails here
    // (the shebang interpreter does not exist). The helper reports ready and
    // then fails, so this exercises the second wait of the shared budget.
    char tmpl[] = "/tmp/popterm-badshell-XXXXXX";
    char* dir = ::mkdtemp(tmpl);
    CHECK(dir != nullptr);
    if (!dir) return;

    const std::string script = std::string(dir) + "/popterm-bad-shell";
    FILE* file = std::fopen(script.c_str(), "w");
    CHECK(file != nullptr);
    if (file) {
        std::fputs("#!/nonexistent/popterm-interpreter\n", file);
        std::fclose(file);
        CHECK(::chmod(script.c_str(), 0755) == 0);
    }

    Pty pty;
    std::string err;
    PtyOptions options;
    options.shell = script;
    const auto start = std::chrono::steady_clock::now();
    const bool ok = spawnOk(pty, options, &err);
    const auto elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start)
            .count();
    CHECK(!ok);
    CHECK(!err.empty());
    CHECK(err.find("exec failed") != std::string::npos);
    // Generous wall-clock bound: 2x the budget tolerates scheduling noise
    // under ASan. The constant check above pins the actual budget; a tight
    // bound here would be flaky.
    CHECK(elapsedMs < 2 * kSpawnBudgetMs);
    CHECK(pty.fd() == -1);
    CHECK(pty.pid() <= 0);

    // Whatever the failure path did, it must not leave a child behind.
    int status = 0;
    errno = 0;
    const pid_t r = ::waitpid(-1, &status, WNOHANG);
    CHECK(r == -1);
    CHECK(errno == ECHILD);

    ::unlink(script.c_str());
    ::rmdir(dir);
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

    // An explicit path that does not exist is rejected before the helper
    // starts, and the message names the shell instead of the helper's generic
    // "exec failed" (a /bin/zsh config on a box without zsh used to land
    // there).
    Pty pty2;
    std::string err2;
    PtyOptions explicitPath;
    explicitPath.shell = "/nonexistent/popterm-test-shell";
    const bool ok2 = spawnOk(pty2, explicitPath, &err2);
    CHECK(!ok2);
    CHECK(err2.find("not found or not executable") != std::string::npos);
    CHECK(pty2.fd() == -1);
    CHECK(pty2.pid() <= 0);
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

// A popterm launched from a shell that already has OSC 133 integration must
// not suppress integration in its own shells: each PTY is a fresh top-level
// terminal shell, so the launcher's sentinel is stripped.
void testShellDoesNotInheritIntegrationSentinel() {
    setenv("POPTERM_SHELL_INTEGRATED", "1", 1);
    Pty pty;
    std::string err;
    PtyOptions options;
    options.shell = "/bin/sh";
    options.args = {"-c",
                    "if [ -n \"$POPTERM_SHELL_INTEGRATED\" ]; "
                    "then echo BAD; else echo GOOD; fi"};
    const bool ok = spawnOk(pty, options, &err);
    unsetenv("POPTERM_SHELL_INTEGRATED");
    CHECK(ok);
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

    testWriteQueuePartialWritesAndEagain();
    testWriteQueueRetriesEintrAndClearsOnHardError();
    testWriteQueueCapDropsNewestBytes();
    testWriteQueueCompactsConsumedPrefix();
    testWriteQueueMoveResetsSource();
    testWriteBackpressureIsLossless();
    testWriteQueueOverflowLogsOnce();
    testWriteAfterCloseIsRejected();

    testExitStatus();
    testExitStatusAvailableAfterHangup();
    testControllingTerminal();
    testEnvPathResolvesShell();
    testTerminateDoesNotBlock();
    testDestructorTerminatesChild();
    testTerminateAfterExit();
    testSpawnWithClosedStdio();
    testSpawnBudgetDeadlineMath();
    testFailedExecLeavesNoChild();
    testMissingShellIsRejected();
    testHelperRecursionGuard();
    testShellDoesNotInheritHelperGuard();
    testShellDoesNotInheritIntegrationSentinel();

    if (gFailures != 0) {
        std::fprintf(stderr, "%d pty check(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("pty: all checks passed\n");
    return EXIT_SUCCESS;
}
