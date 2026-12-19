// Read-only file mapping tests: mapped contents, move semantics and release.
//
// On Linux the process map is inspected so the test proves the mapping exists
// while the object is alive, is not writable, and actually disappears after
// reset()/destruction rather than leaking the virtual mapping.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

#include "core/MappedFile.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, \
                         __LINE__, #cond);                              \
            ++gFailures;                                                \
        }                                                               \
    } while (0)

#if defined(__linux__)
bool procMapsContain(std::string_view needle, bool* writable = nullptr) {
    std::ifstream maps("/proc/self/maps");
    std::string line;
    while (std::getline(maps, line)) {
        if (line.find(needle) == std::string::npos) continue;
        const std::size_t space = line.find(' ');
        if (writable && space != std::string::npos &&
            space + 1 < line.size()) {
            *writable = line[space + 1] == 'w';
        }
        return true;
    }
    return false;
}
#endif

void testMappingContentsAndRelease() {
    char path[] = "/tmp/popterm-mapped-XXXXXX";
    const int fd = ::mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) return;

    constexpr char kContents[] = "mapped font bytes";
    CHECK(::write(fd, kContents, sizeof(kContents) - 1) ==
          static_cast<ssize_t>(sizeof(kContents) - 1));
    CHECK(::close(fd) == 0);

    const std::string needle(path);
    {
        auto mapped = MappedFile::open(needle);
        CHECK(mapped.has_value());
        if (mapped) {
            CHECK(mapped->size() == sizeof(kContents) - 1);
            CHECK(mapped->data() != nullptr);
            CHECK(static_cast<bool>(*mapped));
            CHECK(std::memcmp(mapped->data(), kContents,
                              sizeof(kContents) - 1) == 0);
#if defined(__linux__)
            bool writable = true;
            CHECK(procMapsContain(needle, &writable));
            CHECK(!writable);
#endif
        }
    }
#if defined(__linux__)
    CHECK(!procMapsContain(needle));
#endif

    // Moving transfers the mapping; only the final owner unmaps it.
    {
        auto first = MappedFile::open(needle);
        CHECK(first.has_value());
        if (first) {
            const void* data = first->data();
            const std::size_t size = first->size();
            MappedFile second(std::move(*first));
            CHECK(first->data() == nullptr);
            CHECK(first->size() == 0);
            CHECK(second.data() == data);
            CHECK(second.size() == size);
#if defined(__linux__)
            CHECK(procMapsContain(needle));
#endif
            second.reset();
            CHECK(second.data() == nullptr);
            CHECK(second.size() == 0);
#if defined(__linux__)
            CHECK(!procMapsContain(needle));
#endif
        }
    }

    CHECK(::unlink(path) == 0);
}

void testMappingRejectsBadFiles() {
    CHECK(!MappedFile::open("/tmp/popterm-no-such-mapped-file"));
    CHECK(!MappedFile::open("/tmp"));

    char path[] = "/tmp/popterm-empty-XXXXXX";
    const int fd = ::mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) return;
    CHECK(::close(fd) == 0);
    CHECK(!MappedFile::open(path));
    CHECK(::unlink(path) == 0);
}

}  // namespace

int main() {
    testMappingContentsAndRelease();
    testMappingRejectsBadFiles();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return 1;
    }
    std::printf("all mapped-file tests passed\n");
    return 0;
}
