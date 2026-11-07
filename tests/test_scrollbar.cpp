// Scrollbar arithmetic: thumb sizing, offset/position mapping and the inverse
// used by track clicks and drags. No SDL, no window.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "core/Scrollbar.h"
#include "term/ScreenView.h"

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

void testThumbProportions() {
    const Rect track{100, 50, 8, 400};
    const ScrollbarMetrics bottom = computeScrollbar(track, 20, 20, 0);
    CHECK(bottom.track == track);
    CHECK(bottom.maxOffset == 20);
    CHECK(bottom.visible());
    // 20 visible of 40 total lines -> half the track.
    CHECK(bottom.thumb.h == 200);
    CHECK(bottom.thumb.w == 8);
    // Offset 0 is the live view: the thumb sits at the bottom.
    CHECK(bottom.thumb.y == 250);
    CHECK(bottom.thumb.y + bottom.thumb.h == track.y + track.h);

    // The largest offset is the oldest line: the thumb sits at the top.
    const ScrollbarMetrics top = computeScrollbar(track, 20, 20, 20);
    CHECK(top.thumb.y == 50);

    // Half-way through history -> half the travel.
    const ScrollbarMetrics mid = computeScrollbar(track, 20, 20, 10);
    CHECK(mid.thumb.y == 150);

    // Out-of-range offsets clamp instead of leaving the track.
    const ScrollbarMetrics over = computeScrollbar(track, 20, 20, 999);
    CHECK(over.thumb == top.thumb);
    const ScrollbarMetrics under = computeScrollbar(track, 20, 20, -5);
    CHECK(under.thumb == bottom.thumb);
}

void testMinimumThumb() {
    // 400 * 5 / 1005 is about 2 px; the grab floor raises it to 16.
    const ScrollbarMetrics tiny =
        computeScrollbar(Rect{0, 0, 8, 400}, 5, 1000, 0);
    CHECK(tiny.thumb.h == kScrollbarMinThumbPx);
    CHECK(tiny.thumb.y == 400 - kScrollbarMinThumbPx);

    // A track shorter than the floor keeps the thumb inside the track.
    const ScrollbarMetrics shortTrack =
        computeScrollbar(Rect{0, 0, 8, 10}, 5, 1000, 0);
    CHECK(shortTrack.thumb.h == 10);
    CHECK(shortTrack.thumb.y == 0);
    CHECK(shortTrack.thumb.y + shortTrack.thumb.h == 10);
}

void testHiddenAndDegenerate() {
    // No history -> the caller hides the bar; nothing is draggable.
    const ScrollbarMetrics none =
        computeScrollbar(Rect{0, 0, 8, 400}, 20, 0, 0);
    CHECK(!none.visible());
    CHECK(none.maxOffset == 0);
    CHECK(none.thumb.w == 0 && none.thumb.h == 0);
    CHECK(scrollOffsetForThumbY(none, 200) == 0);

    // Degenerate tracks or viewports return empty metrics, not a zero-divide.
    const Rect valid{0, 0, 8, 400};
    CHECK(!computeScrollbar(Rect{}, 20, 100, 0).visible());
    CHECK(!computeScrollbar(Rect{0, 0, 0, 400}, 20, 100, 0).visible());
    CHECK(!computeScrollbar(Rect{0, 0, 8, 0}, 20, 100, 0).visible());
    CHECK(!computeScrollbar(valid, 0, 100, 0).visible());
    CHECK(!computeScrollbar(valid, -3, 100, 0).visible());
    CHECK(!computeScrollbar(valid, 20, -5, 0).visible());
}

void testInverseRoundTrip() {
    // The travel range (192 px) is at least as large as the offset range
    // (30), so every offset has a distinct thumb position.
    const Rect track{0, 40, 8, 320};
    const int maxOffset = 30;
    for (int offset = 0; offset <= maxOffset; ++offset) {
        const ScrollbarMetrics metrics =
            computeScrollbar(track, 20, maxOffset, offset);
        CHECK(metrics.thumb.h == 128);
        CHECK(scrollOffsetForThumbY(metrics, metrics.thumb.y) == offset);
    }
}

void testTrackClickMapping() {
    const Rect track{0, 100, 8, 320};
    const ScrollbarMetrics metrics = computeScrollbar(track, 20, 30, 0);
    CHECK(metrics.thumb.h == 128);

    // Clicking the top of the track jumps to the oldest line...
    CHECK(scrollOffsetForThumbY(metrics, 100) == 30);
    // ...and the bottom of the travel (or below it) to the live view.
    CHECK(scrollOffsetForThumbY(metrics, 100 + 320 - 128) == 0);
    CHECK(scrollOffsetForThumbY(metrics, 419) == 0);
    // Half-way down the travel is half the offset.
    CHECK(scrollOffsetForThumbY(metrics, 196) == 15);

    // Out-of-track points clamp to the ends.
    CHECK(scrollOffsetForThumbY(metrics, -1000) == 30);
    CHECK(scrollOffsetForThumbY(metrics, 100000) == 0);
}

void testMonotonicMapping() {
    const Rect track{0, 0, 8, 300};
    const int maxOffset = 5000;
    int previous = maxOffset + 1;
    for (int y = 0; y <= 300; y += 7) {
        const int offset = scrollOffsetForThumbY(
            computeScrollbar(track, 10, maxOffset, 0), y);
        CHECK(offset >= 0 && offset <= maxOffset);
        // Larger y is closer to the live view -> a smaller offset.
        CHECK(offset <= previous);
        previous = offset;
    }

    // Thumb positions never move down as the offset grows.
    int previousY = track.y + track.h + 1;
    for (int offset = 0; offset <= maxOffset; offset += 250) {
        const ScrollbarMetrics metrics =
            computeScrollbar(track, 10, maxOffset, offset);
        CHECK(metrics.thumb.y <= previousY);
        CHECK(metrics.thumb.y >= track.y);
        CHECK(metrics.thumb.y + metrics.thumb.h <= track.y + track.h);
        previousY = metrics.thumb.y;
    }
}

// Minimal ScreenView for the default setScrollOffset() implementation. The
// engine override is covered by popterm_term_tests.
struct FakeScreen final : ScreenView {
    int history = 10;
    int offset = 0;
    int ups = 0;
    int downs = 0;

    int cols() const override { return 80; }
    int rows() const override { return 24; }
    Cell cell(int, int) const override { return Cell{}; }
    CursorState cursor() const override { return CursorState{}; }
    int historyLines() const override { return history; }
    int scrollOffset() const override { return offset; }
    void scrollUp(int lines) override {
        ++ups;
        offset = std::min(history, offset + std::max(0, lines));
    }
    void scrollDown(int lines) override {
        ++downs;
        offset = std::max(0, offset - std::max(0, lines));
    }
    void scrollToBottom() override { offset = 0; }
    bool rowWrapped(int) const override { return false; }
    std::string toUtf8(int, int, int, int) const override { return {}; }
    bool rowDirty(int) const override { return false; }
    bool anyDirty() const override { return false; }
    void clearDamage() override {}
    void markAllDirty() override {}
    uint64_t damageGeneration() const override { return 0; }
};

void testDefaultSetScrollOffset() {
    FakeScreen screen;
    screen.setScrollOffset(4);
    CHECK(screen.offset == 4);
    CHECK(screen.ups == 1 && screen.downs == 0);

    screen.setScrollOffset(1);
    CHECK(screen.offset == 1);
    CHECK(screen.ups == 1 && screen.downs == 1);

    // Setting the same offset calls neither scroll method.
    screen.setScrollOffset(1);
    CHECK(screen.ups == 1 && screen.downs == 1);

    // The default implementation relies on the backend's own clamping.
    screen.setScrollOffset(999);
    CHECK(screen.offset == screen.history);
}

}  // namespace

int main() {
    testThumbProportions();
    testMinimumThumb();
    testHiddenAndDegenerate();
    testInverseRoundTrip();
    testTrackClickMapping();
    testMonotonicMapping();
    testDefaultSetScrollOffset();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all scrollbar tests passed\n");
    return EXIT_SUCCESS;
}
