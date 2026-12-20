// Window placement + animation math.
//
// Header-only on purpose: it is pure arithmetic, easy to unit test, and shared
// by the app shell and the platform layers. The requirement is that new
// placements ("global drop-down", slide from an edge, ...) are added here
// without touching window/event code.
#pragma once

#include <algorithm>
#include <array>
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

// How a show/hide transition moves. Placement still decides where the window
// rests; the style only decides how it gets there. Auto keeps the historical
// per-placement motion, so an existing config looks unchanged.
enum class AnimationStyle {
    Auto,    // placement decides: centre scales, edges slide (legacy default)
    Fade,    // alpha only, geometry fixed
    Scale,   // shrink around the target centre, plus fade
    Slide,   // slide in from the placement's edge, plus fade
    Wipe,    // transparent clip reveal left to right, no alpha animation
    Crt,     // CRT power-on: a placeholder picture tears, expands from a
             // scanline, then a white flash dissolves it into the scene
};

inline const char* animationStyleName(AnimationStyle style) {
    switch (style) {
        case AnimationStyle::Auto: return "auto";
        case AnimationStyle::Fade: return "fade";
        case AnimationStyle::Scale: return "scale";
        case AnimationStyle::Slide: return "slide";
        case AnimationStyle::Wipe: return "wipe";
        case AnimationStyle::Crt: return "crt";
    }
    std::unreachable();
}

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

// Ease curve constrained to 0..1. OutBack first crosses 1 at t = 1/(c1+1)
// and only overshoots after that; a fixed-size window that scales its scene
// inside cannot draw an overshoot past the target rect. Stretching that
// monotonic segment across the full duration keeps the motion continuous
// instead of clamping flat after the first crossing.
inline float easeValueNoOvershoot(Ease ease, float t) {
    if (ease == Ease::OutBack) {
        constexpr float c1 = 1.70158f;
        t = std::clamp(t, 0.0f, 1.0f) / (c1 + 1.0f);
    }
    return easeValue(ease, t);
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

// ---------------------------------------------------------------------------
// CRT power-on style
//
// The frame is a placeholder, not the terminal: a synthetic picture made of
// theme-coloured bands on the theme background. It expands from a single
// horizontal scanline, tears sideways, and is finally burnt out by a white
// flash that lets the real scene underneath show through. Everything below is
// a pure function of the summon's seed, the frame index and the eased progress,
// so the state machine stays SDL-free and a test can reproduce a frame exactly.
// ---------------------------------------------------------------------------
inline constexpr int kCrtBandCount = 12;
// Longest sideways displacement of a torn band, as a fraction of the width.
inline constexpr float kCrtMaxShift = 0.055f;
// Share of a band's height painted as a bright slice.
inline constexpr float kCrtBarShare = 0.42f;

struct CrtBand {
    float y = 0.0f;   // top edge, fraction of the window height
    float h = 0.0f;   // height, fraction of the window height
    float dx = 0.0f;  // sideways displacement, -1..1 of kCrtMaxShift
};

struct CrtFrame {
    bool active = false;
    float tube = 0.0f;   // revealed height around the centre line, 0..1
    float tear = 0.0f;   // tear strength, 0..1 (already folded into bands[].dx)
    float cover = 0.0f;  // placeholder layer alpha, 0..1
    float flash = 0.0f;  // white overlay alpha, 0..1
    uint32_t seed = 0;
    std::array<CrtBand, kCrtBandCount> bands{};
};

// splitmix-style finisher: cheap, well mixed, and reproducible everywhere.
inline uint32_t crtHash(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

// 0..1 from a seed and a stream index.
inline float crtRand(uint32_t seed, uint32_t index) {
    return static_cast<float>(crtHash(seed + index * 0x9e3779b9u) >> 8) *
           (1.0f / 16777216.0f);
}

// q is the eased progress (0..1). The phases are fractions of it:
//   0.00 - 0.35  the picture grows from the centre line to full height
//   0.30 - 0.70  the sideways tear decays to nothing
//   0.35 - 0.55  the white flash burns in to full overexposure
//   0.55 - 1.00  the placeholder dissolves under the fading flash
inline CrtFrame computeCrtFrame(uint32_t seed, uint32_t frameIndex, float q) {
    CrtFrame out;
    out.active = true;
    out.seed = seed;
    q = std::clamp(q, 0.0f, 1.0f);

    out.tube = std::clamp(q / 0.35f, 0.0f, 1.0f);
    // Full strength from the first visible area, gone before the picture
    // settles: a tear that fades in would read as a wobble, not as damage.
    out.tear = std::clamp(1.0f - (q - 0.30f) / 0.40f, 0.0f, 1.0f);

    const float coverT = std::clamp((q - 0.55f) / 0.45f, 0.0f, 1.0f);
    out.cover = 1.0f - coverT;
    // No white while the picture is still opening and tearing; it burns in as
    // the tube completes, peaks at 0.55, then outlives the placeholder a little
    // so the reveal reads as a bloom instead of a cut.
    if (q < 0.35f) {
        out.flash = 0.0f;
    } else if (q < 0.55f) {
        out.flash = (q - 0.35f) / 0.20f;
    } else {
        out.flash = std::pow(out.cover, 0.75f);
    }

    // Uneven band boundaries from the summon's seed: equal slices would look
    // like a wobble. Every interior edge keeps at least a third of a regular
    // slice of room, so bands can never cross or collapse.
    constexpr float step = 1.0f / static_cast<float>(kCrtBandCount);
    constexpr float minShare = 0.35f;
    std::array<float, kCrtBandCount + 1> edge{};
    edge[0] = 0.0f;
    edge[kCrtBandCount] = 1.0f;
    for (int i = 1; i < kCrtBandCount; ++i) {
        const float jitter =
            (crtRand(seed, static_cast<uint32_t>(i)) - 0.5f) * step * 0.7f;
        const float lo = edge[i - 1] + step * minShare;
        const float hi = 1.0f - step * minShare *
                                    static_cast<float>(kCrtBandCount - i);
        edge[i] = std::clamp(static_cast<float>(i) * step + jitter, lo,
                             std::max(lo, hi));
    }

    // Which bands tear is a property of the summon; how far they move changes
    // every frame, which is what makes the tear look alive.
    const uint32_t frameSalt = seed ^ (frameIndex * 0x85ebca6bu);
    for (int i = 0; i < kCrtBandCount; ++i) {
        CrtBand& band = out.bands[i];
        band.y = edge[i];
        band.h = edge[i + 1] - edge[i];
        const float alive =
            crtRand(seed, 100 + static_cast<uint32_t>(i)) < 0.55f ? 1.0f : 0.0f;
        band.dx = (crtRand(frameSalt, static_cast<uint32_t>(i)) * 2.0f - 1.0f) *
                  out.tear * alive;
    }
    return out;
}

// The vertical band the placeholder is drawn inside: it grows from the centre
// line to the full window, never thinner than two pixels.
inline Rect crtTubeBand(float tube, int w, int h) {
    const int height = std::max(
        2, static_cast<int>(std::lround(std::clamp(tube, 0.0f, 1.0f) * h)));
    return Rect{0, (h - height) / 2, w, height};
}

// One bright slice of the placeholder picture, in window coordinates.
inline Rect crtBarRect(const CrtBand& band, int w, int h) {
    const int bandTop = static_cast<int>(std::lround(band.y * h));
    const int bandHeight = static_cast<int>(std::lround(band.h * h));
    const int barHeight =
        std::max(1, static_cast<int>(std::lround(band.h * h * kCrtBarShare)));
    const int dx = static_cast<int>(std::lround(band.dx * kCrtMaxShift * w));
    return Rect{dx, bandTop + (bandHeight - barHeight) / 2, w, barHeight};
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

// Scale-in endpoint around the target's centre. Auto's centre placement keeps
// the historical 2% inset; the explicit scale style uses 5% so the motion is
// clearly readable next to a plain fade.
inline Rect scaledRect(const Rect& target, float inset) {
    const int dx = static_cast<int>(target.w * inset);
    const int dy = static_cast<int>(target.h * inset);
    return Rect{target.x + dx, target.y + dy, target.w - 2 * dx,
                target.h - 2 * dy};
}

// Starting rect/opacity/reveal/slide for the "show" animation (and the ending
// state for "hide", played backwards). Wipe keeps the window alpha and uses
// the transparent clip; Slide adds a content offset.
struct TransitionEnds {
    Rect  rect;
    float opacity = 1.0f;
    float reveal = 1.0f;
    float slideX = 0.0f;
    float slideY = 0.0f;
};

inline TransitionEnds computeHiddenState(PlacementMode mode, const Rect& target,
                                         const Rect& screen, int margin,
                                         float slideFraction,
                                         AnimationStyle style,
                                         float visibleOpacity) {
    TransitionEnds out{};
    out.opacity = 0.0f;
    out.reveal = 1.0f;
    out.rect = target;

    if (style == AnimationStyle::Wipe) {
        // The window keeps its alpha; the transparent clip reveals the desktop.
        out.opacity = visibleOpacity;
        out.reveal = 0.0f;
        return out;
    }
    if (style == AnimationStyle::Crt) {
        // The placeholder picture does the reveal; geometry and window alpha
        // stay at their resting values from the first frame.
        out.opacity = visibleOpacity;
        return out;
    }
    if (style == AnimationStyle::Fade) {
        return out;
    }
    if (style == AnimationStyle::Scale) {
        out.rect = scaledRect(target, 0.05f);
        return out;
    }
    if (style == AnimationStyle::Slide) {
        // Renderer-level slide: the window stays at its target and the scene
        // is offset in from the placement's edge. AppKit clamps a partially
        // off-screen window, so moving the window does not work on macOS.
        switch (mode) {
            case PlacementMode::Center:
            case PlacementMode::CursorScreen:
            case PlacementMode::DropDownTop:
                out.slideY = -1.0f;
                break;
            case PlacementMode::SlideFromBottom:
                out.slideY = 1.0f;
                break;
            case PlacementMode::SlideFromLeft:
                out.slideX = -1.0f;
                break;
            case PlacementMode::SlideFromRight:
                out.slideX = 1.0f;
                break;
        }
        return out;
    }

    // Auto keeps the historical per-placement motion.
    switch (mode) {
        case PlacementMode::Center:
        case PlacementMode::CursorScreen:
            // Slight scale-in around the centre, plus fade.
            out.rect = scaledRect(target, 0.02f);
            break;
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
    AnimationStyle style = AnimationStyle::Auto;
};

class Transition {
public:
    // noOvershoot keeps an ease within 0..1: fixed-window scale animations
    // cannot draw an OutBack overshoot past the target rect.
    void begin(const TransitionEnds& from, const TransitionEnds& to,
               uint64_t nowMs, const AnimationSpec& spec,
               bool noOvershoot = false) {
        from_ = from;
        to_ = to;
        startMs_ = nowMs;
        durationMs_ = spec.enabled ? std::max(0, spec.durationMs) : 0;
        ease_ = spec.ease;
        noOvershoot_ = noOvershoot;
    }

    bool running() const {
        return elapsed_ < static_cast<uint64_t>(std::max(0, durationMs_));
    }

    void update(uint64_t nowMs) { elapsed_ = nowMs >= startMs_ ? nowMs - startMs_ : 0; }

    float progress() const {
        if (durationMs_ <= 0) return 1.0f;
        return std::min(1.0f, static_cast<float>(elapsed_) / durationMs_);
    }

    float eased() const {
        const float t = progress();
        return noOvershoot_ ? easeValueNoOvershoot(ease_, t)
                            : easeValue(ease_, t);
    }
    Rect rect() const { return lerpRect(from_.rect, to_.rect, eased()); }
    float opacity() const {
        return lerpFloat(from_.opacity, to_.opacity, eased());
    }
    float reveal() const {
        return lerpFloat(from_.reveal, to_.reveal, eased());
    }
    float slideX() const {
        return lerpFloat(from_.slideX, to_.slideX, eased());
    }
    float slideY() const {
        return lerpFloat(from_.slideY, to_.slideY, eased());
    }
    TransitionEnds ends() const {
        return TransitionEnds{rect(), opacity(), reveal(), slideX(), slideY()};
    }

private:
    TransitionEnds from_{};
    TransitionEnds to_{};
    uint64_t startMs_ = 0;
    uint64_t elapsed_ = 0;
    int durationMs_ = 0;
    Ease ease_ = Ease::OutCubic;
    bool noOvershoot_ = false;
};

}  // namespace pt
