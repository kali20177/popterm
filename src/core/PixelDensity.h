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

}  // namespace pt
