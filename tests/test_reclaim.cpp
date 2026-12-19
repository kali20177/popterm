// Engine memory reclaim: heavy output, cleared scrollback and repeated
// cycles must release reclaimable heap without dropping live terminal state.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "core/Memory.h"
#include "term/VTermEngine.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,   \
                         __LINE__, #cond);                                \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

// /proc/self/status VmRSS in KiB, or -1 where unavailable.
long residentKiB() {
#if defined(__linux__)
    std::ifstream status("/proc/self/status");
    std::string key;
    long value = -1;
    std::string unit;
    while (status >> key) {
        if (key == "VmRSS:") {
            status >> value >> unit;
            return value;
        }
        std::string rest;
        std::getline(status, rest);
    }
#else
    (void)0;
#endif
    return -1;
}

bool canCheckHeapRss() {
#if defined(__linux__) && defined(__GLIBC__) && \
    !defined(__SANITIZE_ADDRESS__)
    return residentKiB() > 0;
#else
    return false;
#endif
}

struct Fixture {
    VTermEngine engine;

    bool init(int cols, int rows, size_t scrollback) {
        std::string err;
        if (!engine.init(cols, rows,
                         [](std::string_view) {}, &err)) {
            std::fprintf(stderr, "engine init failed: %s\n", err.c_str());
            return false;
        }
        engine.setScrollbackLimit(scrollback);
        return true;
    }

    // Feeds enough wrapped lines to fill the scrollback and force eviction.
    void emitBulk(int lines) {
        std::string payload;
        payload.reserve(256);
        for (int i = 0; i < lines; ++i) {
            payload += "line ";
            payload += std::to_string(i);
            payload += " ";
            payload.append(56, 'x');
            if ((i % 37) == 0) {
                payload += "\x1b]133;A\x07prompt> \x1b]133;B\x07";
            }
            payload += "\r\n";
            if (payload.size() >= 64 * 1024) {
                engine.feed(payload);
                payload.clear();
            }
        }
        if (!payload.empty()) engine.feed(payload);
    }
};

void testReleaseIdleMemoryKeepsLiveState() {
    Fixture f;
    const size_t scrollback = 2u * 1024u * 1024u;
    CHECK(f.init(60, 8, scrollback));
    f.emitBulk(4000);
    CHECK(f.engine.historyLines() > 0);

    const int historyBefore = f.engine.historyLines();
    const int rowsBefore = f.engine.rows();
    const std::string lastRow =
        f.engine.toUtf8(0, rowsBefore - 1, f.engine.cols() - 1, rowsBefore - 1);
    const std::vector<SearchMatch> matchesBefore = f.engine.search("line");
    CHECK(!matchesBefore.empty());

    // Reclaim while hidden: live history, search results and the grid remain.
    f.engine.releaseIdleMemory();
    CHECK(f.engine.historyLines() == historyBefore);
    CHECK(f.engine.search("line").size() == matchesBefore.size());
    CHECK(f.engine.toUtf8(0, rowsBefore - 1, f.engine.cols() - 1,
                          rowsBefore - 1) == lastRow);

    // New output still appends and evicts normally afterwards.
    f.engine.feed("after reclaim\r\n");
    CHECK(f.engine.historyLines() >= historyBefore);
    CHECK(!f.engine.search("after reclaim").empty());

    // Clearing the scrollback then reclaiming also releases its capacity and
    // leaves a working screen.
    f.engine.clearScrollback();
    CHECK(f.engine.historyLines() == 0);
    CHECK(f.engine.scrollOffset() == 0);
    f.engine.releaseIdleMemory();
    f.engine.feed("fresh\r\n");
    CHECK(!f.engine.search("fresh").empty());
    CHECK(f.engine.toUtf8(0, 0, f.engine.cols() - 1, f.engine.rows() - 1)
              .find("fresh") != std::string::npos);
}

void testHeavyOutputAndClearReleaseHeap() {
    Fixture f;
    const size_t scrollback = 4u * 1024u * 1024u;
    CHECK(f.init(100, 20, scrollback));

    const bool measure = canCheckHeapRss();
    const long baseline = measure ? residentKiB() : -1;

    // Heavy output overflows the budget many times over; evicted lines are
    // freed into the allocator and must be returned from the hidden path.
    f.emitBulk(90000);
    CHECK(f.engine.historyLines() > 0);
    const long peak = measure ? residentKiB() : -1;

    f.engine.releaseIdleMemory();
    releaseHeapPages();
    const long afterTrim = measure ? residentKiB() : -1;
    if (measure) {
        CHECK(peak > baseline);
        // The hidden trim never grows RSS; evicted lines may already have
        // been returned by the allocator, so only the clear below is required
        // to show a drop.
        CHECK(afterTrim <= peak);
    }

    // Clearing the live scrollback and trimming drops further.
    f.engine.clearScrollback();
    CHECK(f.engine.historyLines() == 0);
    f.engine.releaseIdleMemory();
    releaseHeapPages();
    const long afterClear = measure ? residentKiB() : -1;
    if (measure) {
        CHECK(afterClear <= afterTrim);
        CHECK(peak - afterClear >= 2048);
    }
}

void testRepeatedCyclesStayStable() {
    Fixture f;
    const size_t scrollback = 2u * 1024u * 1024u;
    CHECK(f.init(80, 16, scrollback));

    const bool measure = canCheckHeapRss();
    long firstCycle = -1;
    for (int cycle = 0; cycle < 5; ++cycle) {
        f.emitBulk(12000);
        f.engine.clearScrollback();
        f.engine.releaseIdleMemory();
        releaseHeapPages();
        if (measure) {
            const long rss = residentKiB();
            if (cycle == 0) firstCycle = rss;
            // No unbounded growth across repeated fill/clear/hide cycles.
            CHECK(rss <= firstCycle + 8192);
        }
    }
    // The engine is still usable after the cycles.
    f.engine.feed("still-alive\r\n");
    CHECK(f.engine.toUtf8(0, 0, f.engine.cols() - 1, f.engine.rows() - 1)
              .find("still-alive") != std::string::npos);
}

}  // namespace

int main() {
    testReleaseIdleMemoryKeepsLiveState();
    testHeavyOutputAndClearReleaseHeap();
    testRepeatedCyclesStayStable();

    if (gFailures != 0) {
        std::fprintf(stderr, "%d reclaim check(s) failed\n", gFailures);
        return 1;
    }
    std::printf("reclaim: all checks passed\n");
    return 0;
}
