// Window placement + animation math.
//
// Header-only on purpose: it is pure arithmetic, easy to unit test, and shared
// by the app shell and the platform layers. The requirement is that new
// placements ("global drop-down", slide from an edge, ...) are added here
// without touching window/event code.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

#include "core/Types.h"

namespace pt {

enum class PlacementMode {
    Center,         // centred on the active screen, fade + slight scale
    CursorScreen,   // centred on the screen under the pointer
    DropDownTop,    // quake style: slide down from above the top edge
    SlideFromBottom,
    SlideFromLeft,
    SlideFromRight,
};

enum class Ease {
    Linear,
    OutCubic,
    OutQuint,
    InOutCubic,
    OutBack,
};

inline float easeValue(Ease ease, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    switch (ease) {
        case Ease::Linear:
            return t;
        case Ease::OutCubic: {
            const float u = 1.0f - t;
            return 1.0f - u * u * u;
        }
        case Ease::OutQuint: {
            const float u = 1.0f - t;
            return 1.0f - u * u * u * u * u;
        }
        case Ease::InOutCubic:
            return t < 0.5f ? 4.0f * t * t * t
                            : 1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) / 2.0f;
        case Ease::OutBack: {
            constexpr float c1 = 1.70158f;
            constexpr float c3 = c1 + 1.0f;
            const float u = t - 1.0f;
            return 1.0f + c3 * u * u * u + c1 * u * u;
        }
    }
    std::unreachable();
}

inline int lerpInt(int a, int b, float t) {
    return static_cast<int>(std::lround(a + (b - a) * t));
}

inline Rect lerpRect(const Rect& a, const Rect& b, float t) {
    return Rect{lerpInt(a.x, b.x, t), lerpInt(a.y, b.y, t),
                lerpInt(a.w, b.w, t), lerpInt(a.h, b.h, t)};
}

inline float lerpFloat(float a, float b, float t) {
    return a + (b - a) * t;
}

// Clamp a desired window size into the usable screen area. `padding` bounds the
// maximum size (so a window never touches the edge) but does not force an inset
// on placement offsets such as DropDownTop's margin.
inline Rect clampToScreen(Rect r, const Rect& screen, int padding) {
    const int maxW = std::max(1, screen.w - 2 * padding);
    const int maxH = std::max(1, screen.h - 2 * padding);
    r.w = std::clamp(r.w, 1, maxW);
    r.h = std::clamp(r.h, 1, maxH);
    r.x = std::clamp(r.x, screen.x, screen.x + screen.w - r.w);
    r.y = std::clamp(r.y, screen.y, screen.y + screen.h - r.h);
    return r;
}

// Final resting rect for a placement mode.
inline Rect computeTargetRect(PlacementMode mode, const Rect& screen, int w,
                             int h, int margin, int padding) {
    Rect r{};
    r.w = w;
    r.h = h;
    switch (mode) {
        case PlacementMode::Center:
        case PlacementMode::CursorScreen:
            r.x = screen.x + (screen.w - w) / 2;
            // Slightly above the geometric centre reads better.
            r.y = screen.y + (screen.h - h) / 3;
            break;
        case PlacementMode::DropDownTop:
            r.x = screen.x + (screen.w - w) / 2;
            r.y = screen.y + margin;
            break;
        case PlacementMode::SlideFromBottom:
            r.x = screen.x + (screen.w - w) / 2;
            r.y = screen.y + screen.h - h - margin;
            break;
        case PlacementMode::SlideFromLeft:
            r.x = screen.x + margin;
            r.y = screen.y + (screen.h - h) / 2;
            break;
        case PlacementMode::SlideFromRight:
            r.x = screen.x + screen.w - w - margin;
            r.y = screen.y + (screen.h - h) / 2;
            break;
    }
    return clampToScreen(r, screen, padding);
}

// Starting rect/opacity for the "show" animation (and the ending state for
// "hide", played backwards).
struct TransitionEnds {
    Rect  rect;
    float opacity = 1.0f;
};

inline TransitionEnds computeHiddenState(PlacementMode mode, const Rect& target,
                                         const Rect& screen, int margin,
                                         float slideFraction) {
    TransitionEnds out{};
    out.opacity = 0.0f;
    out.rect = target;

    switch (mode) {
        case PlacementMode::Center:
        case PlacementMode::CursorScreen: {
            // Slight scale-in around the centre, plus fade.
            const int dx = static_cast<int>(target.w * 0.02f);
            const int dy = static_cast<int>(target.h * 0.02f);
            out.rect = Rect{target.x + dx, target.y + dy, target.w - 2 * dx,
                            target.h - 2 * dy};
            break;
        }
        case PlacementMode::DropDownTop:
            out.rect.y = screen.y - target.h - margin -
                         static_cast<int>(target.h * (slideFraction - 1.0f));
            break;
        case PlacementMode::SlideFromBottom:
            out.rect.y = screen.y + screen.h + margin +
                         static_cast<int>(target.h * (slideFraction - 1.0f));
            break;
        case PlacementMode::SlideFromLeft:
            out.rect.x = screen.x - target.w - margin -
                         static_cast<int>(target.w * (slideFraction - 1.0f));
            break;
        case PlacementMode::SlideFromRight:
            out.rect.x = screen.x + screen.w + margin +
                         static_cast<int>(target.w * (slideFraction - 1.0f));
            break;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Transition driver
// ---------------------------------------------------------------------------
struct AnimationSpec {
    bool  enabled = true;
    int   durationMs = 180;
    Ease  ease = Ease::OutCubic;
    float slideFraction = 1.0f;  // 1.0 = start fully outside the screen
};

class Transition {
public:
    void begin(const Rect& from, float fromOpacity, const Rect& to,
               float toOpacity, uint64_t nowMs, const AnimationSpec& spec) {
        from_ = TransitionEnds{from, fromOpacity};
        to_ = TransitionEnds{to, toOpacity};
        startMs_ = nowMs;
        durationMs_ = spec.enabled ? std::max(0, spec.durationMs) : 0;
        ease_ = spec.ease;
    }

    bool running() const {
        return elapsed_ < static_cast<uint64_t>(std::max(0, durationMs_));
    }

    void update(uint64_t nowMs) { elapsed_ = nowMs >= startMs_ ? nowMs - startMs_ : 0; }

    float progress() const {
        if (durationMs_ <= 0) return 1.0f;
        return std::min(1.0f, static_cast<float>(elapsed_) / durationMs_);
    }

    Rect rect() const { return lerpRect(from_.rect, to_.rect, easeValue(ease_, progress())); }
    float opacity() const {
        return lerpFloat(from_.opacity, to_.opacity, easeValue(ease_, progress()));
    }

private:
    TransitionEnds from_{};
    TransitionEnds to_{};
    uint64_t startMs_ = 0;
    uint64_t elapsed_ = 0;
    int durationMs_ = 0;
    Ease ease_ = Ease::OutCubic;
};

}  // namespace pt
