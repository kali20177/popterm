// Read-only memory mapping of a regular file.
//
// The mapping owns no descriptor once open() succeeds: mmap keeps the pages
// backed by the file even after the descriptor is closed, and the PROT_READ
// mapping stays private to this process. Used where a consumer (Dear ImGui's
// font atlas) must read a potentially large file for its entire lifetime
// without paying for a heap copy.
#pragma once

#include <cstddef>
#include <string>

#include "core/Result.h"

namespace pt {

class MappedFile {
public:
    MappedFile() = default;
    ~MappedFile();

    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    MappedFile(MappedFile&& other) noexcept;
    MappedFile& operator=(MappedFile&& other) noexcept;

    // Opens `path` read-only and maps its full contents. The descriptor is
    // closed before returning; the mapping stays valid until reset() or
    // destruction. Empty and non-regular files are rejected.
    static Result<MappedFile> open(const std::string& path);

    const void* data() const { return data_; }
    std::size_t size() const { return size_; }
    explicit operator bool() const { return data_ != nullptr; }

    void reset() noexcept;

private:
    void* data_ = nullptr;
    std::size_t size_ = 0;
};

}  // namespace pt
