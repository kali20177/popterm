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
// Reap latency when no wake byte arrives. A shell exit that nobody asked
// about is noticed within this window; terminate()/stop() wake immediately.
constexpr int kTickMs = 20;
// Statuses are remembered even for children nobody asked about (the exit
// callback may arrive before the reaper stores it). Prune so a long-running
// resident cannot accumulate an unbounded map.
constexpr size_t kMaxStatuses = 256;

int64_t nowMs() {
    struct timespec ts {};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

}  // namespace

int normalizeWaitStatus(int status) {
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return -1;
}

struct ChildReaper::Impl {
    std::thread thread;
    std::atomic<bool> running{false};
    std::atomic<uint64_t> reaped{0};
    mutable std::mutex mutex;
    // pid -> raw waitpid() status. A status may arrive before the app asks for
    // it (fast exits), so it is stored unconditionally.
    std::map<int, int> statuses;
    struct PendingKill {
        int pid = 0;
        int64_t deadlineMs = 0;
    };
    std::vector<PendingKill> kills;
    // Pids that were sent SIGKILL and are not reaped yet. drain() removes them
    // as their status arrives; shutdown waits for this list to empty.
    std::vector<int> killed;
    int wakeRead = -1;
    int wakeWrite = -1;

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
                    for (auto it = kills.begin(); it != kills.end(); ++it) {
                        if (it->pid == pid) {
                            kills.erase(it);
                            break;
                        }
                    }
                    for (auto it = killed.begin(); it != killed.end(); ++it) {
                        if (*it == pid) {
                            killed.erase(it);
                            break;
                        }
                    }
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
            for (auto it = kills.begin(); it != kills.end();) {
                if (force || it->deadlineMs <= now) {
                    due.push_back(it->pid);
                    it = kills.erase(it);
                } else {
                    ++it;
                }
            }
            for (const int pid : due) killed.push_back(pid);
        }
        for (const int pid : due) {
            ::kill(-pid, SIGKILL);
            ::kill(pid, SIGKILL);
        }
    }

    bool killedEmpty() {
        std::lock_guard<std::mutex> lock(mutex);
        return killed.empty();
    }

    // Sleeps until a wake byte, the reap tick, or an interrupt.
    void waitForWork() const {
        if (wakeRead >= 0) {
            struct pollfd pfd {wakeRead, POLLIN, 0};
            int r;
            do {
                r = ::poll(&pfd, 1, kTickMs);
            } while (r < 0 && errno == EINTR);
            return;
        }
        int r;
        do {
            r = ::poll(nullptr, 0, kTickMs);
        } while (r < 0 && errno == EINTR);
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
    std::lock_guard<std::mutex> lock(c.mutex);
    if (c.running.load(std::memory_order_relaxed)) return;
    if (c.thread.joinable()) c.thread.join();  // previous stop()
    c.drainWake();                             // stale bytes from before stop()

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
            c.wakeRead = fds[0];
            c.wakeWrite = fds[1];
            haveWakePipe = true;
        } else {
            ::close(fds[0]);
            ::close(fds[1]);
        }
    }
    if (!haveWakePipe) {
        logWarn("ChildReaper: wake pipe unavailable; reaping on the poll tick");
        c.wakeRead = -1;
        c.wakeWrite = -1;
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
        // Shutdown: nothing tracked may survive the process.
        core.processKills(true);
        core.drainWaitpid();
        for (int i = 0; i < 30; ++i) {
            core.drainWaitpid();
            if (core.killedEmpty()) break;
            struct timespec pause {};
            pause.tv_sec = 0;
            pause.tv_nsec = 10 * 1000 * 1000;
            ::nanosleep(&pause, nullptr);
        }
    });
}

void ChildReaper::terminate(int pid) {
    if (pid <= 0) return;
    start();

    // If the reaper already collected the child, signalling the pid could hit
    // an unrelated process after pid reuse. Consume the status and stop.
    if (takeStatus(pid) >= 0) return;

    // Close the remaining race: if another waiter (the reaper thread) already
    // reaped the child, waitpid returns ECHILD and the pid may be reusable;
    // only signal when waitpid proves the child is still alive (r == 0).
    int status = 0;
    pid_t r;
    do {
        r = ::waitpid(pid, &status, WNOHANG);
    } while (r < 0 && errno == EINTR);
    if (r != 0) return;  // reaped here, or ECHILD: do not signal

    // The child is a session/process-group leader (Pty::spawn uses setsid),
    // so the negative pid reaches its jobs as well.
    ::kill(-pid, SIGHUP);
    ::kill(pid, SIGHUP);

    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->kills.push_back(Impl::PendingKill{pid, nowMs() + kGraceMs});
    }
    impl_->wake();
}

int ChildReaper::takeStatus(int pid) {
    if (pid <= 0) return -1;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto it = impl_->statuses.find(pid);
    if (it == impl_->statuses.end()) return -1;
    const int status = it->second;
    impl_->statuses.erase(it);
    return normalizeWaitStatus(status);
}

uint64_t ChildReaper::reapedCount() const {
    return impl_->reaped.load(std::memory_order_relaxed);
}

void ChildReaper::stop() {
    if (!impl_) return;
    Impl& c = *impl_;
    c.running.store(false, std::memory_order_relaxed);
    c.wake();
    if (c.thread.joinable()) c.thread.join();

    c.processKills(true);
    for (int i = 0; i < 30; ++i) {
        c.drainWaitpid();
        if (c.killedEmpty()) break;
        struct timespec pause {};
        pause.tv_sec = 0;
        pause.tv_nsec = 10 * 1000 * 1000;
        ::nanosleep(&pause, nullptr);
    }

    std::lock_guard<std::mutex> lock(c.mutex);
    if (c.wakeRead >= 0) ::close(c.wakeRead);
    if (c.wakeWrite >= 0) ::close(c.wakeWrite);
    c.wakeRead = -1;
    c.wakeWrite = -1;
    c.statuses.clear();
}

}  // namespace pt
