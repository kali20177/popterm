// Process/thread naming: roundtrip through the OS APIs and platform limits.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "core/ProcessName.h"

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

void testThreadNameRoundtrip() {
    pt::setCurrentThreadName("popterm:test");
    const std::string name = pt::currentThreadName();
    CHECK(name.rfind("popterm:test", 0) == 0);
}

void testThreadNameTruncation() {
    const std::string longName(96, 'x');
    pt::setCurrentThreadName(longName);
    const std::string name = pt::currentThreadName();
    CHECK(!name.empty());
#if defined(__APPLE__)
    CHECK(name.size() <= 63);
#else
    CHECK(name.size() <= 15);
#endif
    // No stale bytes after the truncated name.
    CHECK(name == std::string(name.size(), 'x'));
}

void testProcessNameRoundtrip() {
    // Linux: the main thread's comm is the process name, so this runs after
    // the thread-name checks.
    pt::setProcessName("popterm-test");
    const std::string name = pt::processName();
    CHECK(name.rfind("popterm-test", 0) == 0);
}

}  // namespace

int main() {
    testThreadNameRoundtrip();
    testThreadNameTruncation();
    testProcessNameRoundtrip();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
