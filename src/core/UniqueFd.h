// Move-only RAII owner for a POSIX file descriptor.
//
// Every fd in the process should have exactly one owner. `release()` is only
// for handing the fd to an API that takes ownership; everything else uses
// reset()/destruction so error paths cannot leak.
#pragma once

#include <unistd.h>

namespace pt {

class UniqueFd {
public:
    UniqueFd() = default;
    explicit UniqueFd(int fd) : fd_(fd) {}

    ~UniqueFd() { reset(); }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    UniqueFd(UniqueFd&& other) noexcept : fd_(other.release()) {}
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other) reset(other.release());
        return *this;
    }

    int get() const { return fd_; }
    explicit operator bool() const { return fd_ >= 0; }

    // Relinquishes ownership without closing; the caller must close or pass it
    // to another owner.
    int release() {
        const int fd = fd_;
        fd_ = -1;
        return fd;
    }

    void reset(int fd = -1) {
        if (fd_ >= 0) ::close(fd_);
        fd_ = fd;
    }

    // Closes the descriptor and reports the close result. Prefer reset() or
    // destruction when close errors need no special handling.
    int close() {
        const int fd = release();
        if (fd < 0) return 0;
        return ::close(fd);
    }

private:
    int fd_ = -1;
};

}  // namespace pt
