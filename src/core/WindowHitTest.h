// Window edge/corner hit zones for a frameless, resizable window.
//
// Pure geometry: no SDL. The platform adapter maps a zone onto the
// SDL_HITTEST_RESIZE_* value the window manager understands, and tests can
// exercise the bands headlessly.
#pragma once

#include <algorithm>

namespace pt {

// Resize bands for the frameless window: 5 pt edges and 12 pt corner squares.
inline constexpr int kResizeEdgePx = 5;
inline constexpr int kResizeCornerPx = 12;

enum class WindowHitZone {
    None,
    Left,
    Right,
    Top,
    Bottom,
    TopLeft,
    TopRight,
    BottomLeft,
    BottomRight,
};

// Maps a point in window points onto a resize band. Points inside edgePx of a
// border belong to that border; corner squares of cornerPx win where the two
// bands overlap, so the diagonal handles stay reachable. Points outside the
// window and degenerate sizes return None.
inline WindowHitZone windowHitZone(int w, int h, int x, int y, int edgePx,
                                   int cornerPx) {
    if (w <= 0 || h <= 0 || edgePx <= 0) return WindowHitZone::None;
    if (x < 0 || y < 0 || x >= w || y >= h) return WindowHitZone::None;

    // Never let a band cover more than half the window on very small sizes.
    const int limit = std::max(1, std::min(w, h) / 2);
    const int edge = std::min(edgePx, limit);
    const int corner = std::max(edge, std::min(cornerPx, limit));

    const bool left = x < edge;
    const bool right = x >= w - edge;
    const bool top = y < edge;
    const bool bottom = y >= h - edge;

    const bool nearLeft = x < corner;
    const bool nearRight = x >= w - corner;
    const bool nearTop = y < corner;
    const bool nearBottom = y >= h - corner;

    if (nearTop && nearLeft) return WindowHitZone::TopLeft;
    if (nearTop && nearRight) return WindowHitZone::TopRight;
    if (nearBottom && nearLeft) return WindowHitZone::BottomLeft;
    if (nearBottom && nearRight) return WindowHitZone::BottomRight;

    if (top) return WindowHitZone::Top;
    if (bottom) return WindowHitZone::Bottom;
    if (left) return WindowHitZone::Left;
    if (right) return WindowHitZone::Right;
    return WindowHitZone::None;
}

}  // namespace pt
