#include "term/IoThread.h"

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <deque>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "core/Log.h"

namespace pt {
namespace {

constexpr size_t kReadSize = 64 * 1024;
// A busy session is drained at most this much per wake so it cannot hold the
// session mutex for an unbounded time.
constexpr size_t kMaxDrainPerWake = 1024 * 1024;
// On hang-up there is no more writer, so the rest of the buffered output must
// be read before the exit event is queued. Use a much larger safety bound; if
// it is ever hit the session stays polled and the next wake continues.
constexpr size_t kMaxHangupDrainPerWake = 16 * 1024 * 1024;

struct Session {
    int id = 0;
    int fd = -1;
};

struct Chunk {
    int id = 0;
    std::string data;
};

struct Exit {
    int id = 0;
    int status = -1;
};

struct Core {
    std::thread thread;
    std::atomic<bool> running{false};
    std::mutex mutex;
    // The IoThread owns a dup() of every master so a concurrent pty.close()
    // on the main thread cannot pull the fd number out from under poll().
    std::vector<Session> sessions;
    // Ids removed since their last add. Chunks queued before/around a removal
    // are dropped in pump() so a stale wake cannot deliver another tab's data.
    std::set<int> removed;
    std::deque<Chunk> chunks;
    std::deque<Exit> exits;
    int wakeRead = -1;
    int wakeWrite = -1;
};

void wakeCore(Core& c) {
    if (c.wakeWrite < 0) return;
    const char byte = 1;
    ssize_t n;
    do {
        n = ::write(c.wakeWrite, &byte, 1);
    } while (n < 0 && errno == EINTR);
    // EAGAIN just means a wake-up is already pending.
}

void drainCore(Core& c) {
    char scratch[256];
    for (;;) {
        const ssize_t n = ::read(c.wakeRead, scratch, sizeof(scratch));
        if (n > 0) continue;
        if (n < 0 && errno == EINTR) continue;
        break;  // EAGAIN: pipe drained
    }
}

void enqueueChunk(Core& c, int id, const char* data, size_t len) {
    {
        std::lock_guard<std::mutex> lock(c.mutex);
        Chunk chunk;
        chunk.id = id;
        chunk.data.assign(data, len);
        c.chunks.push_back(std::move(chunk));
    }
    wakeCore(c);
}

bool isLiveLocked(const Core& c, int id, int fd) {
    for (const Session& s : c.sessions) {
        if (s.id == id && s.fd == fd) return true;
    }
    return false;
}

// Removes the session so the fd is not polled again, and reports the hangup
// exactly once. The dup is closed here (the IoThread owns it). Unlike
// removeSession(), the id is *not* marked removed: the final output and the
// exit event must still reach the app so the tab can close cleanly.
void enqueueExit(Core& c, const Session& session) {
    bool found = false;
    int fd = -1;
    {
        std::lock_guard<std::mutex> lock(c.mutex);
        for (auto it = c.sessions.begin(); it != c.sessions.end(); ++it) {
            if (it->id == session.id && it->fd == session.fd) {
                fd = it->fd;
                c.sessions.erase(it);
                found = true;
                break;
            }
        }
        if (found) c.exits.push_back(Exit{session.id, -1});
    }
    if (fd >= 0) ::close(fd);
    if (found) wakeCore(c);
}

void ioLoop(Core* core) {
    Core& c = *core;
    std::vector<char> buffer(kReadSize);
    std::vector<pollfd> pfds;
    std::vector<Session> polled;

    while (c.running.load(std::memory_order_relaxed)) {
        {
            std::lock_guard<std::mutex> lock(c.mutex);
            polled = c.sessions;
        }

        pfds.clear();
        pfds.reserve(polled.size() + 1);
        pfds.push_back(pollfd{c.wakeRead, POLLIN, 0});
        for (const Session& s : polled) {
            pfds.push_back(pollfd{s.fd, POLLIN, 0});
        }

        // A 100 ms timeout also picks up sessions added between the mutex
        // unlock above and poll(), even if the wake byte is lost.
        const int ready =
            ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 100);
        if (ready < 0) {
            if (errno == EINTR) continue;
            logWarn("IoThread: poll failed: %s", std::strerror(errno));
            break;
        }
        if (ready == 0) continue;

        if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) drainCore(c);

        for (size_t i = 1; i < pfds.size(); ++i) {
            const short revents = pfds[i].revents;
            if (revents == 0) continue;
            const Session session = polled[i - 1];
            const bool hangup =
                (revents & (POLLHUP | POLLERR | POLLNVAL)) != 0;

            // Validate and drain while holding the lock: removeSession() closes
            // the dup, so the id/fd pair must still be live between the check
            // and the read. Data is moved out and queued after unlocking.
            std::string data;
            bool live = false;
            bool eof = false;
            bool capped = false;
            {
                std::lock_guard<std::mutex> lock(c.mutex);
                if (!isLiveLocked(c, session.id, session.fd)) continue;
                live = true;
                // On hang-up keep reading even when poll() did not also report
                // POLLIN: bytes buffered before the peer closed must not be
                // dropped. The small cap applies to ordinary POLLIN only; the
                // hangup path uses a much larger bound and defers the exit
                // event if it is ever hit, so no output can be lost.
                if ((revents & POLLIN) || hangup) {
                    const size_t cap = hangup ? kMaxHangupDrainPerWake
                                              : kMaxDrainPerWake;
                    for (;;) {
                        const ssize_t n =
                            ::read(session.fd, buffer.data(), buffer.size());
                        if (n > 0) {
                            data.append(buffer.data(), static_cast<size_t>(n));
                            if (data.size() >= cap) {
                                capped = true;
                                break;
                            }
                            continue;
                        }
                        if (n == 0) {
                            eof = true;
                            break;
                        }
                        if (errno == EINTR) continue;
                        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                        eof = true;  // EIO (Linux) once the child has exited
                        break;
                    }
                }
            }
            if (!live) continue;
            if (hangup && !eof && !capped) {
                // The peer is gone and the drain hit EAGAIN without EOF: the
                // session is finished even if read() never returned 0.
                eof = true;
            }
            if (!data.empty()) {
                enqueueChunk(c, session.id, data.data(), data.size());
            }
            // A capped hangup drain is not EOF: the session stays polled, so
            // the next wake reads the remainder before the exit event.
            if (eof) enqueueExit(c, session);
        }
    }
}

}  // namespace

struct IoThread::Impl final : Core {};

IoThread::IoThread() : impl_(new Impl) {}

IoThread::~IoThread() {
    stop();
    delete impl_;
    impl_ = nullptr;
}

bool IoThread::start(std::string* err) {
    Core& c = *impl_;
    if (c.running.load()) return true;

    int fds[2] = {-1, -1};
    if (::pipe(fds) != 0) {
        if (err) *err = std::string("pipe: ") + std::strerror(errno);
        return false;
    }
    for (int fd : fds) {
        const int status = ::fcntl(fd, F_GETFL, 0);
        if (status >= 0) ::fcntl(fd, F_SETFL, status | O_NONBLOCK);
        const int fdFlags = ::fcntl(fd, F_GETFD, 0);
        if (fdFlags >= 0) ::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC);
    }

    c.wakeRead = fds[0];
    c.wakeWrite = fds[1];
    wakeRead_ = c.wakeRead;
    c.running.store(true);
    c.thread = std::thread([core = &c] { ioLoop(core); });
    return true;
}

void IoThread::stop() {
    if (!impl_) return;
    Core& c = *impl_;
    if (c.running.exchange(false)) wakeCore(c);
    if (c.thread.joinable()) c.thread.join();

    if (c.wakeRead >= 0) ::close(c.wakeRead);
    if (c.wakeWrite >= 0) ::close(c.wakeWrite);
    c.wakeRead = -1;
    c.wakeWrite = -1;
    wakeRead_ = -1;

    std::lock_guard<std::mutex> lock(c.mutex);
    for (const Session& session : c.sessions) {
        if (session.fd >= 0) ::close(session.fd);
    }
    c.sessions.clear();
    c.removed.clear();
}

void IoThread::addSession(int id, int fd) {
    if (!impl_ || fd < 0) return;

    // The main thread may close/reuse its master at any time; poll the dup.
    const int dupFd = ::dup(fd);
    if (dupFd < 0) {
        logWarn("IoThread: dup session %d failed: %s", id,
                std::strerror(errno));
        return;
    }
    const int fdFlags = ::fcntl(dupFd, F_GETFD, 0);
    if (fdFlags >= 0) ::fcntl(dupFd, F_SETFD, fdFlags | FD_CLOEXEC);
    const int statusFlags = ::fcntl(dupFd, F_GETFL, 0);
    if (statusFlags >= 0) {
        ::fcntl(dupFd, F_SETFL, statusFlags | O_NONBLOCK);
    }

    int oldFd = -1;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->removed.erase(id);
        bool updated = false;
        for (Session& s : impl_->sessions) {
            if (s.id == id) {
                oldFd = s.fd;
                s.fd = dupFd;
                updated = true;
                break;
            }
        }
        if (!updated) impl_->sessions.push_back(Session{id, dupFd});
    }
    if (oldFd >= 0) ::close(oldFd);
    wakeCore(*impl_);
}

void IoThread::removeSession(int id) {
    if (!impl_) return;
    int fd = -1;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->removed.insert(id);
        for (auto it = impl_->sessions.begin(); it != impl_->sessions.end();
             ++it) {
            if (it->id == id) {
                fd = it->fd;
                impl_->sessions.erase(it);
                break;
            }
        }
    }
    if (fd >= 0) ::close(fd);
    wakeCore(*impl_);
}

void IoThread::drainWake() {
    if (!impl_ || wakeRead_ < 0) return;
    drainCore(*impl_);
}

size_t IoThread::pendingChunks() const {
    if (!impl_) return 0;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->chunks.size();
}

void IoThread::pump(const DataFn& onData, const ExitFn& onExit) {
    std::deque<Chunk> chunks;
    std::deque<Exit> exits;
    std::set<int> removed;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        chunks.swap(impl_->chunks);
        exits.swap(impl_->exits);
        removed = impl_->removed;
    }

    if (onData) {
        for (const Chunk& chunk : chunks) {
            // A chunk that was queued before removeSession() must not reach
            // the tab that now lives under a different id.
            if (removed.count(chunk.id) != 0) continue;
            onData(chunk.id,
                   std::string_view(chunk.data.data(), chunk.data.size()));
        }
    }
    if (onExit) {
        for (const Exit& exit : exits) {
            if (removed.count(exit.id) != 0) continue;
            onExit(exit.id, exit.status);
        }
    }
}

}  // namespace pt
