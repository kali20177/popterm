#pragma once

#include <algorithm>
#include <cmath>

namespace pt {

// A real display-scale change is at least ~8% (1.25x to 1.333x). Integer
// window sizes on a fractional-scale compositor move the measured ratio by
// under 1% (898pt/1123px is 1.250557 on a 1.25x display), so anything inside
// this tolerance is the same display, not a reason to rebuild the atlas.
inline constexpr float kPixelDensityTolerance = 0.02f;

struct PixelDensityUpdate {
    float density = 1.0f;
    bool changed = false;
};

// `current` is the density already applied to the font atlas; `measured` is
// pixels-per-point from the window's backing store. Invalid measurements keep
// the current density. Valid ones are clamped to the supported 1..4 range and
// rounded to 0.01 so compositor rounding noise is not carried forward.
// A change is reported only when the rounded value is more than
// kPixelDensityTolerance away, which keeps 898x584 at 125% on the same atlas
// as 900x600 while still catching 1x -> 1.25x -> 2x.
inline PixelDensityUpdate resolvePixelDensity(float current, float measured) {
    const float fallback = current > 0.0f ? current : 1.0f;
    if (!(measured > 0.0f)) return PixelDensityUpdate{fallback, false};

    const float clamped = std::clamp(measured, 1.0f, 4.0f);
    const float rounded = std::round(clamped * 100.0f) / 100.0f;
    if (std::fabs(rounded - current) <= kPixelDensityTolerance) {
        return PixelDensityUpdate{current, false};
    }
    return PixelDensityUpdate{rounded, true};
}

}  // namespace pt
