// Single I/O thread multiplexing all PTY master fds (poll on macOS, epoll is
// not required for one or two sessions; poll keeps the code portable).
//
// The thread only reads bytes and enqueues them. Parsing and rendering stay on
// the main thread. Queueing uses a small mutex: contention is negligible and it
// keeps the first implementation obviously correct.
//
// A session is registered through a Channel: the handle identifies the
// registration itself, not the tab id. Events queued before removeSession()
// carry the old channel and are dropped by pump() even when the numeric id has
// already been handed to a new session.
#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "core/Result.h"

namespace pt {

class IoThread {
public:
    class Channel;

    using ChannelPtr = std::shared_ptr<Channel>;

    // One registered session. Never copied: identity is the routing key.
    class Channel final {
    public:
        Channel(const Channel&) = delete;
        Channel& operator=(const Channel&) = delete;

        // Numeric id for logging and UI mapping only; it is deliberately not
        // used to route I/O.
        int id() const noexcept { return id_; }
        // False once removeSession() ran (or the IoThread stopped).
        bool live() const noexcept {
            return live_.load(std::memory_order_acquire);
        }

    private:
        friend class IoThread;

        explicit Channel(int id) : id_(id) {}

        int id_ = 0;
        std::atomic<bool> live_{true};
    };

    using DataFn = std::function<void(const ChannelPtr&, std::string_view)>;
    using ExitFn = std::function<void(const ChannelPtr&, int status)>;

    IoThread();
    ~IoThread();

    IoThread(const IoThread&) = delete;
    IoThread& operator=(const IoThread&) = delete;

    Result<void> start();
    void stop();

    // Dups `fd` (FD_CLOEXEC, non-blocking); the caller keeps ownership of the
    // original. removeSession()/stop() close the duplicate. The returned
    // channel is the only routing identity for this registration; re-adding
    // the same id always produces a new channel.
    Result<ChannelPtr> addSession(int id, int fd);

    // Marks `channel` dead (so already queued events are dropped by pump()),
    // stops polling it and closes the dup. A null/foreign channel is a no-op.
    void removeSession(const ChannelPtr& channel);

    // Main-loop integration: poll() this fd to know when output or an exit is
    // queued for pump(). The I/O thread never drains this notification pipe.
    int wakeFd() const { return wakeRead_; }
    void drainWake();

    // Main-thread consumption. Moves pending chunks out under the lock, then
    // invokes the callbacks without holding it. Events whose channel is no
    // longer live are dropped.
    void pump(const DataFn& onData, const ExitFn& onExit);

    // Number of chunks queued by the I/O thread but not yet moved out by
    // pump(). Diagnostic/test helper; the app itself only uses pump().
    size_t pendingChunks() const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
    int wakeRead_ = -1;
};

}  // namespace pt
