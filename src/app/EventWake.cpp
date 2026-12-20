#include "app/EventWake.h"

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

#include "core/Log.h"
#include "core/ProcessName.h"
#include "core/UniqueFd.h"

namespace pt {
namespace {

void writeByte(int fd) {
    if (fd < 0) return;
    const char byte = 1;
    ssize_t n = 0;
    do {
        n = ::write(fd, &byte, 1);
    } while (n < 0 && errno == EINTR);
    // EAGAIN means a wake byte is already pending.
}

void drainPipe(int fd) {
    if (fd < 0) return;
    char scratch[64];
    for (;;) {
        const ssize_t n = ::read(fd, scratch, sizeof(scratch));
        if (n > 0) continue;
        if (n < 0 && errno == EINTR) continue;
        break;
    }
}

constexpr size_t kMaxWatchFds = 64;

}  // namespace

struct EventWake::Impl {
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<WatchFd> fds;
    uint64_t watchGen = 0;
    uint64_t handledGen = 0;
    bool wantWatch = false;
    bool active = false;
    bool started = false;
    UniqueFd ctrlRead;
    UniqueFd ctrlWrite;
    SignalFn signal;
    std::jthread thread;

    void wakeWorker() {
        if (ctrlWrite) writeByte(ctrlWrite.get());
        cv.notify_all();
    }

    void worker(std::stop_token token) {
        while (!token.stop_requested()) {
            std::vector<WatchFd> local;
            {
                std::unique_lock lock(mutex);
                cv.wait(lock, [&] {
                    return token.stop_requested() ||
                           (wantWatch && watchGen != handledGen);
                });
                if (token.stop_requested()) break;
                handledGen = watchGen;
                local = fds;
                active = true;
            }

            bool readySignal = false;
            for (;;) {
                if (token.stop_requested()) break;
                std::vector<pollfd> pfds;
                pfds.reserve(local.size() + 1);
                pfds.push_back(pollfd{ctrlRead.get(), POLLIN, 0});
                for (const WatchFd& fd : local) {
                    short events = 0;
                    if (fd.read) events |= POLLIN;
                    if (fd.write) events |= POLLOUT;
                    if (fd.fd >= 0 && events != 0) {
                        pfds.push_back(pollfd{fd.fd, events, 0});
                    }
                }
                const int ready =
                    ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), -1);
                if (ready < 0) {
                    if (errno == EINTR) continue;
                    logWarn("event wake: poll failed: {}",
                            std::strerror(errno));
                    // Wake the main loop so it can re-collect sources rather
                    // than leaving it blocked on an event that cannot arrive.
                    readySignal = true;
                    break;
                }
                if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
                    drainPipe(ctrlRead.get());
                }
                {
                    std::lock_guard lock(mutex);
                    if (token.stop_requested() || !wantWatch ||
                        handledGen != watchGen) {
                        break;
                    }
                }
                if (ready > 0) {
                    for (size_t i = 1; i < pfds.size(); ++i) {
                        if (pfds[i].revents != 0) {
                            readySignal = true;
                            break;
                        }
                    }
                }
                if (readySignal) break;
            }

            {
                std::lock_guard lock(mutex);
                active = false;
            }
            cv.notify_all();
            if (readySignal) {
                // One SDL wake event per watch round. The main thread calls
                // relax() when it wakes, which unblocks the next watch().
                SignalFn callback;
                {
                    std::lock_guard lock(mutex);
                    callback = signal;
                }
                if (callback && !token.stop_requested()) callback();
            }
        }
        {
            std::lock_guard lock(mutex);
            active = false;
        }
        cv.notify_all();
    }
};

EventWake::EventWake() : impl_(std::make_unique<Impl>()) {}

EventWake::~EventWake() { stop(); }

Result<void> EventWake::start(SignalFn signal) {
    if (impl_->started) {
        std::lock_guard lock(impl_->mutex);
        impl_->signal = std::move(signal);
        return {};
    }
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

    impl_->ctrlRead = std::move(readEnd);
    impl_->ctrlWrite = std::move(writeEnd);
    impl_->signal = std::move(signal);
    impl_->wantWatch = false;
    impl_->active = false;
    impl_->watchGen = 1;
    impl_->handledGen = 0;

    Impl* raw = impl_.get();
    try {
        impl_->thread = std::jthread([raw](std::stop_token token) {
            setCurrentThreadName("popterm:wake");
            std::stop_callback wakeOnStop(token,
                                          [raw] { raw->wakeWorker(); });
            raw->worker(token);
        });
    } catch (const std::system_error& error) {
        return fail(std::string("thread: ") + error.what());
    }
    impl_->started = true;
    return {};
}

void EventWake::stop() {
    if (!impl_ || !impl_->started) return;
    impl_->thread.request_stop();
    {
        std::lock_guard lock(impl_->mutex);
        impl_->wantWatch = false;
        ++impl_->watchGen;
    }
    impl_->wakeWorker();
    if (impl_->thread.joinable()) impl_->thread.join();
    impl_->started = false;
    impl_->signal = nullptr;
    impl_->fds.clear();
    impl_->ctrlRead.reset();
    impl_->ctrlWrite.reset();
}

void EventWake::watch(std::span<const WatchFd> fds) {
    if (!impl_ || !impl_->started) return;
    std::vector<WatchFd> copy;
    copy.reserve(std::min(fds.size(), kMaxWatchFds));
    for (const WatchFd& fd : fds) {
        if (copy.size() >= kMaxWatchFds) break;
        if (fd.fd < 0 || (!fd.read && !fd.write)) continue;
        copy.push_back(fd);
    }
    {
        std::lock_guard lock(impl_->mutex);
        impl_->fds = std::move(copy);
        impl_->wantWatch = true;
        ++impl_->watchGen;
    }
    impl_->wakeWorker();
}

void EventWake::relax() {
    if (!impl_ || !impl_->started) return;
    std::unique_lock lock(impl_->mutex);
    impl_->wantWatch = false;
    ++impl_->watchGen;
    lock.unlock();
    impl_->wakeWorker();
    lock.lock();
    impl_->cv.wait(lock, [&] { return !impl_->active; });
}

}  // namespace pt
