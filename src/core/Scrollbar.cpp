#include "core/Scrollbar.h"

#include <algorithm>
#include <cstdint>

namespace pt {
namespace {

// Rounds a non-negative numerator/denominator pair to the nearest integer,
// halves up. All values fit int64: tracks are window-sized and history counts
// are bounded by the scrollback byte budget.
int64_t roundedDiv(int64_t num, int64_t den) {
    return (num + den / 2) / den;
}

}  // namespace

ScrollbarMetrics computeScrollbar(Rect track, int viewportRows,
                                  int historyLines, int scrollOffset) {
    ScrollbarMetrics metrics;
    if (track.w <= 0 || track.h <= 0 || viewportRows <= 0 ||
        historyLines <= 0) {
        return metrics;
    }

    metrics.track = track;
    metrics.maxOffset = historyLines;

    // Thumb height is the visible fraction of the whole content
    // (viewport / (viewport + history)), with a grab-sized floor.
    const int64_t total =
        static_cast<int64_t>(viewportRows) + static_cast<int64_t>(historyLines);
    int64_t thumbH =
        roundedDiv(static_cast<int64_t>(track.h) * viewportRows, total);
    const int64_t minH =
        std::min<int64_t>(kScrollbarMinThumbPx, static_cast<int64_t>(track.h));
    thumbH = std::clamp<int64_t>(thumbH, minH, static_cast<int64_t>(track.h));

    const int span = track.h - static_cast<int>(thumbH);
    const int offset = std::clamp(scrollOffset, 0, metrics.maxOffset);
    int thumbY = track.y;
    if (span > 0) {
        // offset == 0 (live view) leaves the thumb at the bottom; the largest
        // offset puts it at the top.
        const int64_t travel = static_cast<int64_t>(span) *
                               (metrics.maxOffset - offset);
        thumbY += static_cast<int>(
            roundedDiv(travel, static_cast<int64_t>(metrics.maxOffset)));
    }

    metrics.thumb = Rect{track.x, thumbY, track.w, static_cast<int>(thumbH)};
    return metrics;
}

int scrollOffsetForThumbY(const ScrollbarMetrics& metrics, int y) {
    if (metrics.maxOffset <= 0 || metrics.thumb.h <= 0 ||
        metrics.track.h <= metrics.thumb.h) {
        return 0;
    }
    const int span = metrics.track.h - metrics.thumb.h;
    const int64_t rel = std::clamp<int64_t>(
        static_cast<int64_t>(y) - metrics.track.y, 0, span);
    const int64_t fromTop =
        roundedDiv(rel * metrics.maxOffset, static_cast<int64_t>(span));
    return std::clamp(metrics.maxOffset - static_cast<int>(fromTop), 0,
                      metrics.maxOffset);
}

}  // namespace pt
