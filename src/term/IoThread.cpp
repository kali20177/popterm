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
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "core/Log.h"

namespace pt {
namespace {

constexpr size_t kReadSize = 64 * 1024;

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
    std::vector<Session> sessions;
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

// Removes the session so the fd is not polled again, and reports the hangup
// exactly once. Removing rather than flagging keeps the fd out of a poll set
// that the main thread may already have closed.
void enqueueExit(Core& c, const Session& session) {
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(c.mutex);
        for (auto it = c.sessions.begin(); it != c.sessions.end(); ++it) {
            if (it->id == session.id && it->fd == session.fd) {
                c.sessions.erase(it);
                found = true;
                break;
            }
        }
        if (found) c.exits.push_back(Exit{session.id, -1});
    }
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

            bool eof = false;
            if (revents & POLLIN) {
                do {
                    const ssize_t n =
                        ::read(session.fd, buffer.data(), buffer.size());
                    if (n > 0) {
                        enqueueChunk(c, session.id, buffer.data(),
                                     static_cast<size_t>(n));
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
                } while (revents & (POLLHUP | POLLERR));
            }
            if (revents & (POLLHUP | POLLERR | POLLNVAL)) eof = true;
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
    c.sessions.clear();
}

void IoThread::addSession(int id, int fd) {
    if (!impl_ || fd < 0) return;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        bool updated = false;
        for (Session& s : impl_->sessions) {
            if (s.id == id) {
                s.fd = fd;
                updated = true;
                break;
            }
        }
        if (!updated) impl_->sessions.push_back(Session{id, fd});
    }
    wakeCore(*impl_);
}

void IoThread::removeSession(int id) {
    if (!impl_) return;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        for (auto it = impl_->sessions.begin(); it != impl_->sessions.end();
             ++it) {
            if (it->id == id) {
                impl_->sessions.erase(it);
                break;
            }
        }
    }
    wakeCore(*impl_);
}

void IoThread::drainWake() {
    if (!impl_ || wakeRead_ < 0) return;
    drainCore(*impl_);
}

void IoThread::pump(const DataFn& onData, const ExitFn& onExit) {
    std::deque<Chunk> chunks;
    std::deque<Exit> exits;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        chunks.swap(impl_->chunks);
        exits.swap(impl_->exits);
    }

    if (onData) {
        for (const Chunk& chunk : chunks) {
            onData(chunk.id,
                   std::string_view(chunk.data.data(), chunk.data.size()));
        }
    }
    if (onExit) {
        for (const Exit& exit : exits) onExit(exit.id, exit.status);
    }
}

}  // namespace pt
