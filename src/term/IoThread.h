// Single I/O thread multiplexing all PTY master fds (poll on macOS, epoll is
// not required for one or two sessions; poll keeps the code portable).
//
// The thread only reads bytes and enqueues them. Parsing and rendering stay on
// the main thread. Queueing uses a small mutex: contention is negligible and it
// keeps the first implementation obviously correct.
#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "core/Result.h"

namespace pt {

class IoThread {
public:
    using DataFn = std::function<void(int session, std::string_view data)>;
    using ExitFn = std::function<void(int session, int status)>;

    IoThread();
    ~IoThread();

    IoThread(const IoThread&) = delete;
    IoThread& operator=(const IoThread&) = delete;

    Result<void> start();
    void stop();

    // Dups `fd` (FD_CLOEXEC, non-blocking); the caller keeps ownership of the
    // original. removeSession()/stop() close the duplicate.
    Result<void> addSession(int id, int fd);
    void removeSession(int id);

    // Main loop integration: poll() this fd to know when data is available.
    int wakeFd() const { return wakeRead_; }
    void drainWake();

    // Main-thread consumption. Moves pending chunks out under the lock, then
    // invokes the callbacks without holding it.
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
