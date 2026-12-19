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
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "core/Log.h"
#include "core/ProcessName.h"
#include "core/UniqueFd.h"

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
    IoThread::ChannelPtr channel;
    UniqueFd fd;
};

// A snapshot of a session for one poll() call: the fd is borrowed, not owned.
// The channel pointer keeps the identity stable for the whole wake, even if
// the main thread removes and re-adds the same numeric id meanwhile.
struct PollTarget {
    IoThread::ChannelPtr channel;
    int fd = -1;
};

struct Chunk {
    IoThread::ChannelPtr channel;
    std::string data;
};

struct Exit {
    IoThread::ChannelPtr channel;
    int status = -1;
};

struct Core {
    std::jthread thread;
    // True while the thread is running. A failed poll() stops the loop, so a
    // plain joinable() check is not enough for start().
    std::atomic<bool> active{false};
    std::mutex mutex;
    // The IoThread owns a dup() of every master so a concurrent pty teardown
    // on the main thread cannot pull the fd number out from under poll().
    std::vector<Session> sessions;
    // Queued events keep their channel alive; pump() drops those whose
    // channel is no longer live (removed or replaced by a re-used id).
    std::deque<Chunk> chunks;
    std::deque<Exit> exits;
    // Internal wake pipe for addSession/removeSession/stop and ioLoop.
    UniqueFd wakeRead;
    UniqueFd wakeWrite;
    // Main-loop notification pipe. Only enqueueChunk/enqueueExit write here;
    // ioLoop never drains it, so a data wake cannot be cancelled by the I/O
    // thread's own poll loop before the main thread sees it.
    UniqueFd notifyRead;
    UniqueFd notifyWrite;
};

void writeWakeByte(UniqueFd& writeFd) {
    if (!writeFd) return;
    const char byte = 1;
    ssize_t n = 0;
    do {
        n = ::write(writeFd.get(), &byte, 1);
    } while (n < 0 && errno == EINTR);
    // EAGAIN just means a wake-up is already pending.
}

void wakeCore(Core& c) { writeWakeByte(c.wakeWrite); }
void notifyCore(Core& c) { writeWakeByte(c.notifyWrite); }

void drainFd(UniqueFd& readFd) {
    if (!readFd) return;
    char scratch[256];
    for (;;) {
        const ssize_t n = ::read(readFd.get(), scratch, sizeof(scratch));
        if (n > 0) continue;
        if (n < 0 && errno == EINTR) continue;
        break;  // EAGAIN: pipe drained
    }
}

void drainCore(Core& c) { drainFd(c.wakeRead); }

void enqueueChunk(Core& c, const IoThread::ChannelPtr& channel,
                  const char* data, size_t len) {
    {
        std::lock_guard<std::mutex> lock(c.mutex);
        Chunk chunk;
        chunk.channel = channel;
        chunk.data.assign(data, len);
        c.chunks.push_back(std::move(chunk));
    }
    notifyCore(c);
}

bool isLiveLocked(const Core& c, const IoThread::ChannelPtr& channel, int fd) {
    for (const Session& s : c.sessions) {
        if (s.channel.get() == channel.get() && s.fd.get() == fd) return true;
    }
    return false;
}

// Removes the session so the fd is not polled again, and reports the hangup
// exactly once. The dup is closed here (the IoThread owns it). Unlike
// removeSession(), the channel stays live: the final output and the exit event
// must still reach the app so the tab can close cleanly. The app drops the
// channel afterwards through removeSession().
void enqueueExit(Core& c, const PollTarget& session) {
    bool found = false;
    UniqueFd fd;
    {
        std::lock_guard<std::mutex> lock(c.mutex);
        for (auto it = c.sessions.begin(); it != c.sessions.end(); ++it) {
            if (it->channel.get() == session.channel.get() &&
                it->fd.get() == session.fd) {
                fd = std::move(it->fd);
                c.sessions.erase(it);
                found = true;
                break;
            }
        }
        if (found) c.exits.push_back(Exit{session.channel, -1});
    }
    // fd closes here, after the lock is released.
    if (found) notifyCore(c);
}

void ioLoop(Core& c, std::stop_token token) {
    std::stop_callback wakeOnStop(token, [&c] { wakeCore(c); });
    std::vector<char> buffer(kReadSize);
    std::vector<pollfd> pfds;
    std::vector<PollTarget> polled;

    while (!token.stop_requested()) {
        {
            std::lock_guard<std::mutex> lock(c.mutex);
            polled.clear();
            polled.reserve(c.sessions.size());
            for (const Session& s : c.sessions) {
                polled.push_back(PollTarget{s.channel, s.fd.get()});
            }
        }

        pfds.clear();
        pfds.reserve(polled.size() + 1);
        pfds.push_back(pollfd{c.wakeRead.get(), POLLIN, 0});
        for (const PollTarget& s : polled) {
            pfds.push_back(pollfd{s.fd, POLLIN, 0});
        }

        // A 100 ms timeout also picks up sessions added between the mutex
        // unlock above and poll(), even if the wake byte is lost.
        const int ready =
            ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 100);
        if (ready < 0) {
            if (errno == EINTR) continue;
            logWarn("IoThread: poll failed: {}", std::strerror(errno));
            break;
        }
        if (ready == 0) continue;

        if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) drainCore(c);

        for (size_t i = 1; i < pfds.size(); ++i) {
            const short revents = pfds[i].revents;
            if (revents == 0) continue;
            const PollTarget session = polled[i - 1];
            const bool hangup =
                (revents & (POLLHUP | POLLERR | POLLNVAL)) != 0;

            // Validate and drain while holding the lock: removeSession() closes
            // the dup, so the channel/fd pair must still be live between the
            // check and the read. Data is moved out and queued after unlocking.
            std::string data;
            bool live = false;
            bool eof = false;
            bool capped = false;
            {
                std::lock_guard<std::mutex> lock(c.mutex);
                if (!isLiveLocked(c, session.channel, session.fd)) continue;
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
                enqueueChunk(c, session.channel, data.data(), data.size());
            }
            // A capped hangup drain is not EOF: the session stays polled, so
            // the next wake reads the remainder before the exit event.
            if (eof) enqueueExit(c, session);
        }
    }
    c.active.store(false, std::memory_order_relaxed);
}

}  // namespace

struct IoThread::Impl final : Core {};

IoThread::IoThread() : impl_(new Impl) {}

IoThread::~IoThread() {
    stop();
    delete impl_;
    impl_ = nullptr;
}

Result<void> IoThread::start() {
    Core& c = *impl_;
    if (c.active.load(std::memory_order_relaxed)) return {};
    if (c.thread.joinable()) c.thread.join();  // previous stop()

    auto makePipe = [](UniqueFd* read, UniqueFd* write) -> Result<void> {
        int fds[2] = {-1, -1};
        if (::pipe(fds) != 0) {
            return fail(std::string("pipe: ") + std::strerror(errno));
        }
        UniqueFd readEnd(fds[0]);
        UniqueFd writeEnd(fds[1]);
        for (const int fd : {readEnd.get(), writeEnd.get()}) {
            const int status = ::fcntl(fd, F_GETFL, 0);
            if (status < 0 ||
                ::fcntl(fd, F_SETFL, status | O_NONBLOCK) != 0) {
                return fail(std::string("fcntl(F_SETFL): ") +
                            std::strerror(errno));
            }
            const int fdFlags = ::fcntl(fd, F_GETFD, 0);
            if (fdFlags < 0 ||
                ::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC) != 0) {
                return fail(std::string("fcntl(F_SETFD): ") +
                            std::strerror(errno));
            }
        }
        *read = std::move(readEnd);
        *write = std::move(writeEnd);
        return {};
    };
    UniqueFd read;
    UniqueFd write;
    if (auto made = makePipe(&read, &write); !made) return made;
    UniqueFd notifyRead;
    UniqueFd notifyWrite;
    if (auto made = makePipe(&notifyRead, &notifyWrite); !made) return made;

    std::lock_guard<std::mutex> lock(c.mutex);
    if (c.active.load(std::memory_order_relaxed)) return {};
    c.wakeRead = std::move(read);
    c.wakeWrite = std::move(write);
    c.notifyRead = std::move(notifyRead);
    c.notifyWrite = std::move(notifyWrite);
    c.active.store(true, std::memory_order_relaxed);
    c.thread = std::jthread([this](std::stop_token token) {
        setCurrentThreadName("popterm:io");
        ioLoop(*impl_, token);
    });
    wakeRead_ = c.notifyRead.get();
    logDebug("io: thread started");
    return {};
}

void IoThread::stop() {
    if (!impl_) return;
    Core& c = *impl_;
    if (c.thread.joinable()) {
        // The stop_callback registered by ioLoop writes the wake byte, so the
        // poll() returns immediately instead of waiting for its 100 ms tick.
        c.thread.request_stop();
        c.thread.join();
    }
    c.active.store(false, std::memory_order_relaxed);

    std::lock_guard<std::mutex> lock(c.mutex);
    for (Session& s : c.sessions) {
        s.channel->live_.store(false, std::memory_order_release);
    }
    c.wakeRead.reset();
    c.wakeWrite.reset();
    c.notifyRead.reset();
    c.notifyWrite.reset();
    c.sessions.clear();
    wakeRead_ = -1;
    logDebug("io: thread stopped");
}

Result<IoThread::ChannelPtr> IoThread::addSession(int id, int fd) {
    if (!impl_ || fd < 0) return fail("invalid session fd");

    // The main thread may close/reuse its master at any time; poll the dup.
    UniqueFd dupFd(::dup(fd));
    if (!dupFd) {
        return fail(std::string("dup session ") + std::to_string(id) + ": " +
                    std::strerror(errno));
    }
    const int fdFlags = ::fcntl(dupFd.get(), F_GETFD, 0);
    if (fdFlags < 0 ||
        ::fcntl(dupFd.get(), F_SETFD, fdFlags | FD_CLOEXEC) != 0) {
        return fail(std::string("fcntl(F_SETFD): ") + std::strerror(errno));
    }
    const int statusFlags = ::fcntl(dupFd.get(), F_GETFL, 0);
    if (statusFlags < 0 ||
        ::fcntl(dupFd.get(), F_SETFL, statusFlags | O_NONBLOCK) != 0) {
        return fail(std::string("fcntl(F_SETFL): ") + std::strerror(errno));
    }

    // Every registration owns a fresh channel: an id that was used before gets
    // a new identity, so stale events queued for the old session can never be
    // attributed to this one.
    ChannelPtr channel(new Channel(id));
    std::vector<UniqueFd> replaced;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        for (auto it = impl_->sessions.begin(); it != impl_->sessions.end();) {
            if (it->channel->id_ == id) {
                it->channel->live_.store(false, std::memory_order_release);
                replaced.push_back(std::move(it->fd));
                it = impl_->sessions.erase(it);
            } else {
                ++it;
            }
        }
        impl_->sessions.push_back(Session{channel, std::move(dupFd)});
    }
    // Replaced fds close here, after the lock is released.
    wakeCore(*impl_);
    logDebug("io: session {} registered", id);
    return channel;
}

void IoThread::removeSession(const ChannelPtr& channel) {
    if (!impl_ || !channel) return;
    UniqueFd fd;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        channel->live_.store(false, std::memory_order_release);
        for (auto it = impl_->sessions.begin(); it != impl_->sessions.end();
             ++it) {
            if (it->channel.get() == channel.get()) {
                fd = std::move(it->fd);
                impl_->sessions.erase(it);
                break;
            }
        }
    }
    // fd closes here, after the lock is released.
    wakeCore(*impl_);
    logDebug("io: session {} removed", channel->id());
}

void IoThread::drainWake() {
    if (!impl_) return;
    drainFd(impl_->notifyRead);
}

size_t IoThread::pendingChunks() const {
    if (!impl_) return 0;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->chunks.size();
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
            // A chunk that was queued before removeSession() (or before the id
            // was re-registered under a new channel) must not reach the tab
            // that now lives under the same numeric id.
            if (!chunk.channel->live()) continue;
            onData(chunk.channel,
                   std::string_view(chunk.data.data(), chunk.data.size()));
        }
    }
    if (onExit) {
        for (const Exit& exit : exits) {
            if (!exit.channel->live()) continue;
            onExit(exit.channel, exit.status);
        }
    }
}

}  // namespace pt
