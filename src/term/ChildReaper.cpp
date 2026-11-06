#include "term/ChildReaper.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "core/Log.h"

namespace pt {
namespace {

// How long a closed tab waits for SIGHUP to take effect before SIGKILL.
constexpr int64_t kGraceMs = 150;
// Reap latency while a SIGKILL is pending (bounds the escalation delay).
constexpr int kBusyTickMs = 20;
// Idle reap latency: a shell exit that nobody asked about is noticed within
// this window. takeStatus() can still collect it on demand.
constexpr int kIdleTickMs = 100;
// Statuses are remembered even for children nobody asked about (the exit
// callback may arrive before the reaper stores it). Prune so a long-running
// resident cannot accumulate an unbounded map.
constexpr size_t kMaxStatuses = 256;
// Shutdown waits this long past the HUP grace before force-killing.
constexpr int64_t kShutdownSlackMs = 50;

int normalizeWaitStatus(int status) {
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return -1;
}

int64_t nowMs() {
    struct timespec ts {};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

void sleepMs(int ms) {
    struct timespec pause {};
    pause.tv_sec = 0;
    pause.tv_nsec = static_cast<long>(ms) * 1000 * 1000;
    ::nanosleep(&pause, nullptr);
}

}  // namespace

struct ChildReaper::Impl {
    std::thread thread;
    std::atomic<bool> running{false};
    std::atomic<uint64_t> reaped{0};
    mutable std::mutex mutex;
    // Serializes every waitpid() with the terminate() decision. Without it the
    // reaper can reap a child between terminate()'s liveness check and its
    // kill, and a reused pid could receive the signal. Lock order: reapMutex
    // before mutex, never the other way around.
    std::mutex reapMutex;
    // pid -> raw waitpid() status. A status may arrive before the app asks for
    // it (fast exits), so it is stored unconditionally.
    std::map<int, int> statuses;
    struct PendingKill {
        int pid = 0;
        int64_t deadlineMs = 0;
    };
    // SIGHUP was sent; SIGKILL is due at deadlineMs.
    std::vector<PendingKill> pendingKills;
    // SIGKILL was sent and the pid is not reaped yet. Shutdown waits for this
    // list to empty.
    std::vector<int> awaitingReap;
    int wakeRead = -1;
    int wakeWrite = -1;

    // Caller holds mutex. A pid can only be in one of the two lists, but
    // erasing from both is cheap and keeps callers simple.
    void purgeLocked(int pid) {
        for (auto it = pendingKills.begin(); it != pendingKills.end(); ++it) {
            if (it->pid == pid) {
                pendingKills.erase(it);
                break;
            }
        }
        for (auto it = awaitingReap.begin(); it != awaitingReap.end(); ++it) {
            if (*it == pid) {
                awaitingReap.erase(it);
                break;
            }
        }
    }

    void wake() {
        if (wakeWrite < 0) return;
        const char byte = 1;
        ssize_t n;
        do {
            n = ::write(wakeWrite, &byte, 1);
        } while (n < 0 && errno == EINTR);
        // EAGAIN means a wake byte is already pending.
    }

    void drainWake() {
        if (wakeRead < 0) return;
        char scratch[64];
        for (;;) {
            const ssize_t n = ::read(wakeRead, scratch, sizeof(scratch));
            if (n > 0) continue;
            if (n < 0 && errno == EINTR) continue;
            break;  // EAGAIN: drained
        }
    }

    void drainWaitpid() {
        std::lock_guard<std::mutex> reap(reapMutex);
        for (;;) {
            int status = 0;
            const pid_t pid = ::waitpid(-1, &status, WNOHANG);
            if (pid > 0) {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (statuses.size() >= kMaxStatuses) {
                        statuses.erase(statuses.begin());
                    }
                    statuses[static_cast<int>(pid)] = status;
                    purgeLocked(static_cast<int>(pid));
                }
                reaped.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            if (pid < 0 && errno == EINTR) continue;
            break;  // 0: children still running, -1: ECHILD
        }
    }

    void processKills(bool force) {
        std::vector<int> due;
        {
            std::lock_guard<std::mutex> lock(mutex);
            const int64_t now = nowMs();
            for (auto it = pendingKills.begin(); it != pendingKills.end();) {
                if (force || it->deadlineMs <= now) {
                    due.push_back(it->pid);
                    it = pendingKills.erase(it);
                } else {
                    ++it;
                }
            }
            for (const int pid : due) awaitingReap.push_back(pid);
        }
        for (const int pid : due) {
            // A caller may have reaped the pid directly (tests, diagnostics).
            // Never signal a pid that no longer exists: after pid reuse that
            // would hit an unrelated process.
            if (::kill(pid, 0) != 0 && errno == ESRCH) {
                std::lock_guard<std::mutex> lock(mutex);
                purgeLocked(pid);
                continue;
            }
            ::kill(-pid, SIGKILL);
            ::kill(pid, SIGKILL);
        }
    }

    bool awaitingReapEmpty() const {
        std::lock_guard<std::mutex> lock(mutex);
        return awaitingReap.empty();
    }

    bool hasPendingWork() const {
        std::lock_guard<std::mutex> lock(mutex);
        // Keep the fast tick until the SIGKILLed child is actually reaped, not
        // just until the signal was sent.
        return !pendingKills.empty() || !awaitingReap.empty();
    }

    // Sleeps until a wake byte, the reap tick, or an interrupt.
    void waitForWork() const {
        const int tick = hasPendingWork() ? kBusyTickMs : kIdleTickMs;
        if (wakeRead >= 0) {
            struct pollfd pfd {wakeRead, POLLIN, 0};
            int r;
            do {
                r = ::poll(&pfd, 1, tick);
            } while (r < 0 && errno == EINTR);
            return;
        }
        int r;
        do {
            r = ::poll(nullptr, 0, tick);
        } while (r < 0 && errno == EINTR);
    }

    // Graceful shutdown: let pending SIGKILLs reach their deadline, then force
    // whatever is left and reap it. Bounded by grace + slack + 300 ms.
    void finishPending() {
        const int64_t deadline = nowMs() + kGraceMs + kShutdownSlackMs;
        for (;;) {
            drainWaitpid();
            processKills(false);
            if (awaitingReapEmpty()) return;
            if (nowMs() >= deadline) break;
            sleepMs(10);
        }
        processKills(true);
        for (int i = 0; i < 30; ++i) {
            drainWaitpid();
            if (awaitingReapEmpty()) return;
            sleepMs(10);
        }
        drainWaitpid();
    }
};

ChildReaper& ChildReaper::instance() {
    static ChildReaper reaper;
    return reaper;
}

ChildReaper::ChildReaper() : impl_(new Impl) {}

ChildReaper::~ChildReaper() {
    stop();
    delete impl_;
    impl_ = nullptr;
}

void ChildReaper::start() {
    Impl& c = *impl_;
    std::thread stale;
    {
        std::lock_guard<std::mutex> lock(c.mutex);
        if (c.running.load(std::memory_order_relaxed)) return;
        if (c.thread.joinable()) stale = std::move(c.thread);
    }
    // Join outside the lock: the old thread's exit path takes it.
    if (stale.joinable()) stale.join();

    int fds[2] = {-1, -1};
    bool haveWakePipe = false;
    if (::pipe(fds) == 0) {
        bool ok = true;
        for (const int fd : fds) {
            const int status = ::fcntl(fd, F_GETFL, 0);
            if (status < 0 ||
                ::fcntl(fd, F_SETFL, status | O_NONBLOCK) != 0) {
                ok = false;
            }
            const int fdFlags = ::fcntl(fd, F_GETFD, 0);
            if (fdFlags < 0 ||
                ::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC) != 0) {
                ok = false;
            }
        }
        if (ok) {
            haveWakePipe = true;
        } else {
            ::close(fds[0]);
            ::close(fds[1]);
            fds[0] = fds[1] = -1;
        }
    }

    std::lock_guard<std::mutex> lock(c.mutex);
    if (c.running.load(std::memory_order_relaxed)) {
        // Lost a race with another start(); discard the pipe we just made.
        if (haveWakePipe) {
            ::close(fds[0]);
            ::close(fds[1]);
        }
        return;
    }
    if (!haveWakePipe) {
        logWarn("ChildReaper: wake pipe unavailable; reaping on the poll tick");
        c.wakeRead = -1;
        c.wakeWrite = -1;
    } else {
        c.wakeRead = fds[0];
        c.wakeWrite = fds[1];
    }

    c.running.store(true, std::memory_order_relaxed);
    c.thread = std::thread([this] {
        Impl& core = *impl_;
        while (core.running.load(std::memory_order_relaxed)) {
            core.waitForWork();
            core.drainWake();
            core.drainWaitpid();
            core.processKills(false);
        }
        core.finishPending();
    });
}

void ChildReaper::terminate(int pid) {
    if (pid <= 0) return;
    start();

    bool queued = false;
    {
        // Serialize with every waitpid(): nobody can reap this pid between the
        // liveness check and the signal, so a reused pid cannot be hit.
        std::lock_guard<std::mutex> reap(impl_->reapMutex);
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            const auto it = impl_->statuses.find(pid);
            if (it != impl_->statuses.end()) {
                impl_->statuses.erase(it);  // already reaped
                return;
            }
        }

        int status = 0;
        pid_t r;
        do {
            r = ::waitpid(pid, &status, WNOHANG);
        } while (r < 0 && errno == EINTR);
        if (r != 0) return;  // reaped here, or ECHILD: do not signal

        // The child is a session/process-group leader (Pty::spawn uses
        // setsid), so the negative pid reaches its jobs as well.
        ::kill(-pid, SIGHUP);
        ::kill(pid, SIGHUP);
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            impl_->pendingKills.push_back(
                Impl::PendingKill{pid, nowMs() + kGraceMs});
        }
        queued = true;
    }
    if (queued) impl_->wake();
}

int ChildReaper::takeStatus(int pid) {
    if (pid <= 0) return -1;
    std::lock_guard<std::mutex> reap(impl_->reapMutex);
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        const auto it = impl_->statuses.find(pid);
        if (it != impl_->statuses.end()) {
            const int status = it->second;
            impl_->statuses.erase(it);
            return normalizeWaitStatus(status);
        }
    }
    // One non-blocking reap is allowed here: pty EOF can arrive before the
    // reaper's next tick, and the exit log wants the real status. The reaper
    // thread remains the primary waiter; this path never blocks.
    int status = 0;
    pid_t r;
    do {
        r = ::waitpid(pid, &status, WNOHANG);
    } while (r < 0 && errno == EINTR);
    if (r == pid) {
        // We own the reap now; drop any pending SIGKILL so it cannot fire at a
        // reused pid.
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->purgeLocked(pid);
        return normalizeWaitStatus(status);
    }
    return -1;
}

uint64_t ChildReaper::reapedCount() const {
    return impl_->reaped.load(std::memory_order_relaxed);
}

void ChildReaper::stop() {
    if (!impl_) return;
    Impl& c = *impl_;
    const bool started = c.running.load(std::memory_order_relaxed) ||
                         c.thread.joinable() || c.wakeRead >= 0 ||
                         c.wakeWrite >= 0;
    if (!started) return;

    c.running.store(false, std::memory_order_relaxed);
    c.wake();
    if (c.thread.joinable()) c.thread.join();
    c.finishPending();

    std::lock_guard<std::mutex> lock(c.mutex);
    if (c.wakeRead >= 0) ::close(c.wakeRead);
    if (c.wakeWrite >= 0) ::close(c.wakeWrite);
    c.wakeRead = -1;
    c.wakeWrite = -1;
    c.statuses.clear();
    c.pendingKills.clear();
    c.awaitingReap.clear();
}

}  // namespace pt
