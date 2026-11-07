// Bounded FIFO for bytes a non-blocking fd did not accept yet.
//
// The queue keeps an offset into its backing buffer instead of erasing the
// consumed prefix after every partial write. The prefix is compacted once it
// is both non-trivial and at least half the buffer, so appends stay amortised
// O(1) and the backing storage stays bounded by the capacity.
//
// Not thread-safe: Pty owns one instance and is only used from the UI thread.
#pragma once

#include <sys/types.h>

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace pt {

class WriteQueue final {
public:
    // Default cap for queued input. A shell that never reads cannot make the
    // terminal grow beyond this; further bytes are dropped and reported by
    // append().
    static constexpr size_t kDefaultCapacity = 1024 * 1024;

    // Non-blocking writer: > 0 bytes accepted, 0 for would-block, or -errno
    // for a hard failure. EINTR is retried by flush().
    using Writer = std::function<ssize_t(std::string_view)>;

    explicit WriteQueue(size_t capacity = kDefaultCapacity);

    WriteQueue(const WriteQueue&) = delete;
    WriteQueue& operator=(const WriteQueue&) = delete;
    // The moved-from queue is left empty and usable: the backing buffer is
    // moved out and its offset reset. A defaulted move would leave offset_
    // pointing past a now-empty buffer_, making pending() underflow and
    // front() throw on the source.
    WriteQueue(WriteQueue&& other) noexcept;
    WriteQueue& operator=(WriteQueue&& other) noexcept;

    // Appends `bytes` in order. Returns the number of bytes dropped because
    // the queue was full (the newest bytes are dropped).
    size_t append(std::string_view bytes);

    // Writes the queued prefix until it is empty, the writer reports
    // would-block, or a hard error occurs. Returns the number of bytes
    // written. On a hard error the queue is cleared and `*error` receives the
    // positive errno; otherwise `*error` is 0.
    size_t flush(const Writer& writer, int* error = nullptr);

    size_t pending() const { return buffer_.size() - offset_; }
    bool empty() const { return pending() == 0; }
    size_t capacity() const { return capacity_; }

    // The queued tail, in write order. Empty when nothing is pending.
    std::string_view front() const;

    // Removes `n` already-written bytes from the front. Compacts the backing
    // buffer opportunistically so repeated partial writes do not copy the
    // remainder every time.
    void consume(size_t n);

    void clear();

private:
    void compact();

    std::string buffer_;
    size_t offset_ = 0;  // consumed prefix inside buffer_
    size_t capacity_;
};

}  // namespace pt
