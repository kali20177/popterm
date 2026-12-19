// Scrollback history memory and latency benchmark.
//
// Fills one engine's 8 MiB history budget with a workload, then reports the
// resident/heap growth and the latency of scrolling, searching and copying a
// large history. Run each workload in a fresh process so the baseline RSS is
// not shared between rows.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "term/VTermEngine.h"

using namespace pt;

namespace {

long residentKb() {
#if defined(__linux__)
    std::ifstream statm("/proc/self/statm");
    long total = 0;
    long resident = 0;
    if (!(statm >> total >> resident)) return -1;
    return resident * 4;
#else
    return -1;
#endif
}

#if defined(__GLIBC__)
size_t heapBytes() { return mallinfo2().uordblks; }
#else
size_t heapBytes() { return 0; }
#endif

double nowMs() {
    using namespace std::chrono;
    return duration<double, std::milli>(
               steady_clock::now().time_since_epoch())
        .count();
}

struct Workload {
    const char* name = "";
    int cols = 80;
    int rows = 24;
    size_t budget = 8u * 1024u * 1024u;
    int lineWidth = 80;
    bool colored = false;
    bool wide = false;
};

std::string makeLine(int index, const Workload& w) {
    if (w.wide) {
        std::string line;
        int width = 0;
        while (width + 7 <= w.lineWidth - 2) {
            line += "你好abc";
            width += 7;
        }
        line += "e\xCC\x81";
        return line;
    }
    std::string text = std::to_string(index) + ":";
    while (static_cast<int>(text.size()) < w.lineWidth) {
        text.push_back(static_cast<char>('a' + (index % 26)));
    }
    text.resize(static_cast<size_t>(w.lineWidth));
    if (!w.colored) return text;

    std::string encoded;
    encoded.reserve(text.size() * 5);
    for (size_t i = 0; i < text.size(); ++i) {
        if (i % 20 == 0) {
            encoded += "\x1b[38;5;";
            encoded += std::to_string((index + static_cast<int>(i)) % 256);
            encoded += "m";
        }
        encoded.push_back(text[i]);
    }
    encoded += "\x1b[0m";
    return encoded;
}

void run(const Workload& w, int lineCount, bool measureLatency) {
    const long rssBefore = residentKb();

    VTermEngine engine;
    std::string err;
    if (!engine.init(w.cols, w.rows, [](std::string_view) {}, &err)) {
        std::fprintf(stderr, "init failed: %s\n", err.c_str());
        std::exit(1);
    }
    engine.setScrollbackLimit(w.budget);
    const long rssInit = residentKb();
    const size_t heapInit = heapBytes();

    for (int i = 0; i < lineCount; ++i) {
        engine.feed(makeLine(i, w));
        engine.feed("\r\n");
    }

    const long rssFull = residentKb();
    const size_t heapFull = heapBytes();
    const int history = engine.historyLines();
    const uint64_t evicted = engine.evictedLines();

    std::printf("workload=%s budget=%zu fed=%d history=%d evicted=%llu\n",
                w.name, w.budget, lineCount, history,
                static_cast<unsigned long long>(evicted));
    std::printf("memory=%s rss_before=%ldKiB rss_init=%ldKiB rss_full=%ldKiB "
                "delta_fill=%ldKiB heap_delta_fill=%zuB\n",
                w.name, rssBefore, rssInit, rssFull, rssFull - rssInit,
                heapFull - heapInit);
    if (!measureLatency) return;

    // Scroll through a hundred evenly spaced positions and materialise the
    // visible rows at each one, the work a user's scrollbar drag performs.
    double scrollTotal = 0;
    constexpr int kScrollSamples = 100;
    for (int i = 0; i < kScrollSamples; ++i) {
        const int offset = static_cast<int>(
            static_cast<int64_t>(history) * i / (kScrollSamples - 1));
        const double start = nowMs();
        engine.setScrollOffset(offset);
        for (int y = 0; y < w.rows; ++y) {
            const std::span<const Cell> row = engine.row(y);
            volatile uint32_t cp = row.empty() ? 0 : row[0].cp;
            (void)cp;
        }
        scrollTotal += nowMs() - start;
    }
    engine.scrollToBottom();

    // A miss scans the whole logical-line space; that is the worst-case search
    // without the 10k match cap cutting it short early.
    double searchTotal = 0;
    constexpr int kSearchSamples = 5;
    for (int i = 0; i < kSearchSamples; ++i) {
        const double start = nowMs();
        const std::vector<SearchMatch> matches =
            engine.search("zzz-not-present-in-this-history");
        searchTotal += nowMs() - start;
        (void)matches;
    }

    // Copy one viewport from the oldest history and copy the whole history.
    engine.setScrollOffset(history);
    const double viewStart = nowMs();
    const std::string view =
        engine.toUtf8(0, 0, w.cols - 1, w.rows - 1);
    const double copyView = nowMs() - viewStart;
    engine.scrollToBottom();

    const int totalRows = history + engine.rows();
    const double allStart = nowMs();
    const std::string all =
        engine.toUtf8Absolute(0, 0, w.cols - 1, totalRows - 1);
    const double copyAll = nowMs() - allStart;

    std::printf("latency=%s scroll_render_ms=%.3f search_miss_ms=%.3f "
                "copy_view_ms=%.3f copy_all_ms=%.3f copy_view_bytes=%zu "
                "copy_all_bytes=%zu\n",
                w.name, scrollTotal / kScrollSamples,
                searchTotal / kSearchSamples, copyView, copyAll, view.size(),
                all.size());
}

void printUsage() {
    std::printf(
        "popterm scrollback memory and latency benchmark.\n"
        "\n"
        "Usage: popterm_bench_scrollback [workload] [lines] [--latency]\n"
        "\n"
        "Workloads: plain20 plain40 plain80 color80 wide long (default "
        "plain80).\n"
        "Each workload fills the 8 MiB per-pane scrollback budget in a fresh\n"
        "process; pass --latency to also measure scroll/search/copy.\n");
}

int workloadCount() { return 6; }

Workload workloadAt(const char* name) {
    if (std::strcmp(name, "plain20") == 0) {
        return Workload{.name = "plain20", .lineWidth = 20};
    }
    if (std::strcmp(name, "plain40") == 0) {
        return Workload{.name = "plain40", .lineWidth = 40};
    }
    if (std::strcmp(name, "plain80") == 0) {
        return Workload{.name = "plain80", .lineWidth = 80};
    }
    if (std::strcmp(name, "color80") == 0) {
        return Workload{.name = "color80", .lineWidth = 80, .colored = true};
    }
    if (std::strcmp(name, "wide") == 0) {
        return Workload{.name = "wide", .lineWidth = 80, .wide = true};
    }
    if (std::strcmp(name, "long") == 0) {
        return Workload{.name = "long",
                        .cols = 200,
                        .lineWidth = 200};
    }
    return {};
}

}  // namespace

int main(int argc, char** argv) {
    const char* name = "plain80";
    int lineCount = 120000;
    bool latency = false;
    int positional = 0;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--latency") == 0) {
            latency = true;
        } else if (std::strcmp(argv[i], "-h") == 0 ||
                   std::strcmp(argv[i], "--help") == 0) {
            printUsage();
            return 0;
        } else if (positional == 0) {
            name = argv[i];
            ++positional;
        } else if (positional == 1) {
            lineCount = std::atoi(argv[i]);
            if (lineCount <= 0) {
                std::fprintf(stderr, "invalid line count\n");
                return 2;
            }
            ++positional;
        } else {
            std::fprintf(stderr, "unexpected argument: %s\n", argv[i]);
            return 2;
        }
    }
    Workload w = workloadAt(name);
    if (w.name[0] == '\0') {
        std::fprintf(stderr, "unknown workload: %s\n", name);
        std::fprintf(stderr, "workloads:");
        for (int i = 0; i < workloadCount(); ++i) {
            static constexpr const char* kNames[] = {
                "plain20", "plain40", "plain80", "color80", "wide", "long"};
            std::fprintf(stderr, " %s", kNames[i]);
        }
        std::fprintf(stderr, "\n");
        return 2;
    }
    run(w, lineCount, latency);
    return 0;
}
