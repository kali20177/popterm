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
