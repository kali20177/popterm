#include "core/MappedFile.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <utility>

#include "core/UniqueFd.h"

namespace pt {

MappedFile::~MappedFile() { reset(); }

MappedFile::MappedFile(MappedFile&& other) noexcept
    : data_(other.data_), size_(other.size_) {
    other.data_ = nullptr;
    other.size_ = 0;
}

MappedFile& MappedFile::operator=(MappedFile&& other) noexcept {
    if (this != &other) {
        reset();
        data_ = other.data_;
        size_ = other.size_;
        other.data_ = nullptr;
        other.size_ = 0;
    }
    return *this;
}

Result<MappedFile> MappedFile::open(const std::string& path) {
    UniqueFd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
    if (!fd) {
        const int err = errno;
        return fail("cannot open " + path + ": " + std::strerror(err), err);
    }

    struct stat info {};
    if (::fstat(fd.get(), &info) != 0) {
        const int err = errno;
        return fail("cannot stat " + path + ": " + std::strerror(err), err);
    }
    if (!S_ISREG(info.st_mode)) {
        return fail("not a regular file: " + path, EINVAL);
    }
    if (info.st_size <= 0) {
        return fail("file is empty: " + path, EINVAL);
    }

    const auto size = static_cast<std::size_t>(info.st_size);
    void* data = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd.get(), 0);
    if (data == MAP_FAILED) {
        const int err = errno;
        return fail("cannot map " + path + ": " + std::strerror(err), err);
    }

    MappedFile mapped;
    mapped.data_ = data;
    mapped.size_ = size;
    return mapped;
}

void MappedFile::reset() noexcept {
    if (data_ != nullptr) {
        (void)::munmap(data_, size_);
    }
    data_ = nullptr;
    size_ = 0;
}

}  // namespace pt
