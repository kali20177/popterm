// PTY + child process management (POSIX: macOS and Linux).
#pragma once

#include <chrono>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/Result.h"
#include "core/UniqueFd.h"
#include "term/WriteQueue.h"

namespace pt {

// Internal re-exec helper used to create a controlling terminal without
// fork(): posix_spawn() runs `popterm --pty-helper <slave> <cwd> <exe> -- ...`,
// and that fresh process calls setsid() before opening the slave. main() must
// dispatch this before any other startup work.
bool isPtyHelperInvocation(int argc, char** argv);
int runPtyHelper(int argc, char** argv);

// Total time spawn() may spend waiting for the helper: the readiness report
// and the exec confirmation share one steady-clock deadline, so a slow helper
// can never cost twice the budget. A healthy helper reports ready in ~4 ms;
// this is a generous 400 ms failure bound for a wedged system, not a latency
// target. It is 2.5x tighter than the old two-independent-500 ms worst case.
// A truly hung helper still blocks the caller (the UI thread for a new tab)
// for at most this long, plus the bounded SIGKILL/reap on the failure path.
// If startup profiling ever shows that matters, the next step is an async
// spawn, not a longer timeout.
inline constexpr int kSpawnBudgetMs = 400;

// Whole milliseconds left until `deadline`, clamped to 0 once it has passed.
// Pure helper so the shared-deadline arithmetic is unit-tested without timing
// a real hang. poll() treats 0 as a non-blocking check, so an exhausted budget
// never sleeps again.
inline int remainingSpawnMs(std::chrono::steady_clock::time_point deadline,
                            std::chrono::steady_clock::time_point now) {
    if (now >= deadline) return 0;
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - now);
    return static_cast<int>(left.count());
}

struct PtyOptions {
    std::string shell;                     // empty -> $SHELL or /bin/sh
    std::vector<std::string> args;         // extra args after the shell
    std::string cwd;                       // empty -> $HOME
    int cols = 80;
    int rows = 24;
    // Extra environment variables ("KEY=VALUE").
    std::vector<std::string> env;
};

class Pty {
public:
    Pty() = default;
    ~Pty();

    Pty(const Pty&) = delete;
    Pty& operator=(const Pty&) = delete;
    // Move transfers the master fd and the child pid; the source must not
    // terminate the child it no longer owns.
    Pty(Pty&& other) noexcept
        : master_(std::move(other.master_)),
          pid_(other.pid_),
          writes_(std::move(other.writes_)),
          droppedWriteBytes_(other.droppedWriteBytes_),
          writeBroken_(other.writeBroken_),
          overflowLogged_(other.overflowLogged_) {
        other.pid_ = -1;
    }
    Pty& operator=(Pty&&) noexcept = delete;

    Result<void> spawn(const PtyOptions& options);

    // Closes the master and hands the child to ChildReaper: SIGHUP now,
    // SIGKILL after a short grace, reaped off the UI thread. Returns
    // immediately; safe on an already-exited or already-reaped child.
    void terminate();

    int fd() const { return master_.get(); }
    int pid() const { return pid_; }
    bool valid() const { return master_.get() >= 0; }

    // Non-blocking write with lossless backpressure. On EAGAIN the un-written
    // tail is queued (bounded by kWriteQueueCapacity) and retried by
    // flushPending(). Returns false when bytes were dropped: the queue
    // overflowed (newest bytes dropped, one warning per episode) or the pty
    // failed (queue cleared, logged once).
    bool write(std::string_view bytes);

    // Retries queued bytes. Returns true when nothing is pending. An empty
    // queue costs one comparison, so this is safe to call every UI turn.
    bool flushPending();

    bool hasPendingWrites() const { return !writes_.empty(); }
    size_t pendingWriteBytes() const { return writes_.pending(); }
    // Total bytes rejected by the bounded queue (diagnostics/tests).
    size_t droppedWriteBytes() const { return droppedWriteBytes_; }

    static constexpr size_t kWriteQueueCapacity =
        WriteQueue::kDefaultCapacity;

    bool resize(int cols, int rows);

    // Non-blocking reap. Returns -1 while the child is still alive.
    int tryReap();

private:
    // Writes directly to the master. Returns the number of bytes accepted;
    // `*error` is 0 when the kernel took everything or stopped at EAGAIN after
    // a prefix, and a positive errno for a hard failure.
    size_t writeDirect(std::string_view bytes, int* error);
    void noteWriteError(int error);
    void noteOverflow(size_t dropped);

    UniqueFd master_;
    int pid_ = -1;
    WriteQueue writes_;
    size_t droppedWriteBytes_ = 0;
    bool writeBroken_ = false;     // hard error seen; skip further syscalls
    bool overflowLogged_ = false;  // one warning per overflow episode
};

}  // namespace pt
