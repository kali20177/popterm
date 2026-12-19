#pragma once

#include <algorithm>
#include <cmath>

namespace pt {

// A real display-scale change differs by at least ~0.083 (1.25x to 1.333x).
// Integer window sizes on a fractional-scale compositor move the measured
// backing ratio by under 0.001 (898pt/1123px is 1.250557 on a 1.25x display),
// so this absolute deadband is far above the noise and far below the next real
// scale. It is not a percentage: at 4x it allows only a 0.5% move.
inline constexpr float kPixelDensityTolerance = 0.02f;

struct PixelDensityUpdate {
    float density = 1.0f;
    bool changed = false;
};

// Backing pixels per window point on one axis. A zero or failed measurement
// (SDL not initialized, window minimized) is treated as 1x, the same fallback
// the renderer uses when it cannot query the window size.
inline float pixelsPerPoint(int points, int pixels) {
    return points > 0 && pixels > 0
               ? static_cast<float>(pixels) / static_cast<float>(points)
               : 1.0f;
}

// Snap one logical coordinate to the nearest whole backing pixel. Glyph
// quads are laid out in points but rasterized at backing-pixel density, so on
// fractional display scales their corners land between pixels unless snapped
// to the grid the atlas was baked for.
inline float snapToPixelGrid(float logical, float scale) {
    if (!(scale > 0.0f)) return logical;
    return std::round(logical * scale) / scale;
}

// Snap a logical length to a whole number of backing pixels (at least
// `minPixels` when positive). Snapping both endpoints independently would let
// a glyph bitmap or a 1 pt rule change its physical width from cell to cell;
// snapping the length itself keeps it constant.
inline float snapSpanToPixelGrid(float length, float scale,
                                 float minPixels = 0.0f) {
    if (!(length > 0.0f) || !(scale > 0.0f)) return length;
    float pixels = std::round(length * scale);
    if (pixels < minPixels) pixels = minPixels;
    return pixels / scale;
}

// Shared logical-to-backing-pixel snapping for the painters. A non-positive
// scale disables snapping on that axis, which keeps the default (unscaled)
// paths byte-for-byte identical to the unsnapped coordinates. Grid helpers
// round the same boundary index for adjacent cells, so neighbouring origins
// and spans meet exactly instead of leaving a gap or overlap.
struct PixelSnap {
    float scaleX = 0.0f;
    float scaleY = 0.0f;

    float x(float logical) const { return snapToPixelGrid(logical, scaleX); }
    float y(float logical) const { return snapToPixelGrid(logical, scaleY); }
    float width(float logical) const {
        return snapSpanToPixelGrid(logical, scaleX, 1.0f);
    }
    float height(float logical) const {
        return snapSpanToPixelGrid(logical, scaleY, 1.0f);
    }
    float gridX(int origin, int cellSize, int index) const {
        return x(static_cast<float>(origin + index * cellSize));
    }
    float gridY(int origin, int cellSize, int index) const {
        return y(static_cast<float>(origin + index * cellSize));
    }
    float gridWidth(int origin, int cellSize, int start, int count) const {
        return gridX(origin, cellSize, start + count) -
               gridX(origin, cellSize, start);
    }
    float gridHeight(int origin, int cellSize, int start, int count) const {
        return gridY(origin, cellSize, start + count) -
               gridY(origin, cellSize, start);
    }
};

// `current` is the density already applied to the font atlas; `measured` is
// pixels-per-point from the window's backing store. A non-positive
// measurement falls back to 1x, matching the previous behaviour. The value is
// clamped to the supported 1..4 range and stored as measured: the tolerance,
// not rounding, keeps compositor rounding noise from rebuilding the atlas, so
// a 133% display keeps its exact raster scale.
inline PixelDensityUpdate resolvePixelDensity(float current, float measured) {
    if (!(measured > 0.0f)) measured = 1.0f;
    const float clamped = std::clamp(measured, 1.0f, 4.0f);
    if (std::fabs(clamped - current) <= kPixelDensityTolerance) {
        return PixelDensityUpdate{current, false};
    }
    return PixelDensityUpdate{clamped, true};
}

// One axis of a window whose backing ratio is measured every frame. During a
// resize the raw ratio moves by a fraction of a thousandth while the display
// scale is unchanged, so keeping the resolved density here stops the settings
// panel's ImGui atlas from re-baking on every integer size change.
struct StablePixelDensity {
    float density = 1.0f;

    bool update(float measured) {
        const PixelDensityUpdate next = resolvePixelDensity(density, measured);
        if (!next.changed) return false;
        density = next.density;
        return true;
    }
};

}  // namespace pt
