#include "term/WriteQueue.h"

#include <algorithm>
#include <cerrno>

namespace pt {
namespace {

// Below this the erase() cost is not worth it; above it, compact once the
// consumed prefix reaches half the buffer so the copy is amortised.
constexpr size_t kCompactThreshold = 4096;

}  // namespace

WriteQueue::WriteQueue(size_t capacity)
    : capacity_(capacity == 0 ? kDefaultCapacity : capacity) {}

WriteQueue::WriteQueue(WriteQueue&& other) noexcept
    : buffer_(std::move(other.buffer_)),
      offset_(other.offset_),
      capacity_(other.capacity_) {
    // The moved-from buffer is valid but unspecified; clearing it makes the
    // source observably empty. offset_ must be reset either way: leaving it
    // above the new buffer_.size() breaks pending()/front().
    other.buffer_.clear();
    other.offset_ = 0;
}

WriteQueue& WriteQueue::operator=(WriteQueue&& other) noexcept {
    if (this != &other) {
        buffer_ = std::move(other.buffer_);
        offset_ = other.offset_;
        capacity_ = other.capacity_;
        other.buffer_.clear();
        other.offset_ = 0;
    }
    return *this;
}

size_t WriteQueue::append(std::string_view bytes) {
    if (bytes.empty()) return 0;

    const size_t room = capacity_ - std::min(capacity_, pending());
    const size_t keep = std::min(bytes.size(), room);
    if (keep == 0) return bytes.size();

    // Compacting first keeps buffer_.size() <= capacity_ even when the
    // consumed prefix is still resident.
    if (offset_ != 0 && buffer_.size() + keep > capacity_) compact();
    buffer_.append(bytes.substr(0, keep));
    return bytes.size() - keep;
}

size_t WriteQueue::flush(const Writer& writer, int* error) {
    if (error) *error = 0;

    size_t written = 0;
    while (!empty()) {
        const ssize_t n = writer(front());
        if (n > 0) {
            const size_t before = pending();
            consume(static_cast<size_t>(n));
            written += before - pending();
            continue;
        }
        if (n == 0 || n == -EAGAIN || n == -EWOULDBLOCK) break;
        if (n == -EINTR) continue;
        if (error) *error = static_cast<int>(-n);
        clear();
        break;
    }
    return written;
}

std::string_view WriteQueue::front() const {
    return std::string_view(buffer_).substr(offset_);
}

void WriteQueue::consume(size_t n) {
    offset_ += std::min(n, pending());
    if (offset_ == buffer_.size()) {
        clear();
    } else if (offset_ >= kCompactThreshold && offset_ * 2 >= buffer_.size()) {
        compact();
    }
}

void WriteQueue::clear() {
    buffer_.clear();
    offset_ = 0;
}

void WriteQueue::compact() {
    if (offset_ == 0) return;
    buffer_.erase(0, offset_);
    offset_ = 0;
}

}  // namespace pt
