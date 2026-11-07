// Scrollback scrollbar arithmetic: track/thumb geometry and the mapping
// between a scroll offset and a thumb position.
//
// Pure integer math with no SDL and no engine dependency, so App (input and
// rendering) and the headless tests agree on one definition. Convention: a
// scroll offset counts lines scrolled up from the live screen, so offset 0 is
// the live view and puts the thumb at the bottom of the track; offset
// historyLines() is the oldest line and puts it at the top.
#pragma once

#include "core/Types.h"

namespace pt {

// Smallest thumb the user can comfortably grab, in pixels. A shorter track
// clamps the thumb to the track height instead.
inline constexpr int kScrollbarMinThumbPx = 16;

struct ScrollbarMetrics {
    Rect track;         // full-height hit/render area on the grid's right edge
    Rect thumb;         // current handle; empty when the bar is hidden
    int maxOffset = 0;  // historyLines(): largest valid scroll offset

    bool visible() const { return thumb.w > 0 && thumb.h > 0; }
};

// Computes the thumb for a track. `viewportRows` is the number of live grid
// rows, `historyLines` the scrollback line count and `scrollOffset` the
// current viewport position. Returns empty rects (and maxOffset 0) when there
// is no history or the track/rows are degenerate.
ScrollbarMetrics computeScrollbar(Rect track, int viewportRows,
                                  int historyLines, int scrollOffset);

// Inverse of the thumb-position mapping: the scroll offset whose thumb top is
// at `y` (clamped to the track). Used for track clicks and drags; the result
// is always in [0, maxOffset].
int scrollOffsetForThumbY(const ScrollbarMetrics& metrics, int y);

// Frame-layer description of the bar. App fills it from the engine state and
// the router's hover/drag flags; the painter only draws it.
struct ScrollbarOverlay {
    Rect track;
    Rect thumb;
    bool hovered = false;
    bool dragging = false;
};

}  // namespace pt
