// Display geometry shared by the platform backends.
//
// SDL already tracks every display, so this query lives in one place instead
// of being reimplemented per backend. Coordinates are SDL screen coordinates:
// the same space as IPlatform::activeScreenUsableBounds() and
// SDL_SetWindowPosition.
#pragma once

#include <algorithm>
#include <cstddef>
#include <span>

#include "core/Types.h"

struct SDL_Window;

namespace pt {

// Index of the display whose usable area overlaps `rect` the most, or -1 when
// none does. A rect straddling two displays belongs to the one it covers most.
// Pure so the choice is testable without a video driver.
inline int bestDisplayIndex(const Rect& rect, std::span<const Rect> usable) {
    int best = -1;
    int bestArea = 0;
    for (std::size_t i = 0; i < usable.size(); ++i) {
        const Rect& display = usable[i];
        if (display.w <= 0 || display.h <= 0) continue;
        const int w = std::min(rect.x + rect.w, display.x + display.w) -
                      std::max(rect.x, display.x);
        const int h = std::min(rect.y + rect.h, display.y + display.h) -
                      std::max(rect.y, display.y);
        if (w <= 0 || h <= 0) continue;
        const int area = w * h;
        if (area > bestArea) {
            bestArea = area;
            best = static_cast<int>(i);
        }
    }
    return best;
}

// Usable area (excludes menu bar / dock / taskbar) of the display that holds
// most of `rect`. A rect that lies on no display at all — a pin left behind by
// an unplugged monitor — falls back to the display under the pointer, then the
// primary display. Returns an empty rect when SDL reports no display.
Rect displayUsableBoundsContaining(const Rect& rect);

// Pick a usable display area when the display SDL associates with a window can
// no longer be resolved. `preferred` is that cached display's area; `primary`
// is the primary display's area; `displays` are every existing display's
// usable area. Empty rects are skipped, and an empty result means SDL reports
// no usable display at all.
inline Rect resolveDisplayUsableBounds(const Rect& preferred,
                                       const Rect& primary,
                                       std::span<const Rect> displays) {
    if (preferred.w > 0 && preferred.h > 0) return preferred;
    if (primary.w > 0 && primary.h > 0) return primary;
    for (const Rect& display : displays) {
        if (display.w > 0 && display.h > 0) return display;
    }
    return Rect{};
}

// Usable area of the display that holds `window`, resolved through SDL's
// window-to-display query (the window's last output on Wayland). This is the
// reliable choice there because the compositor owns the real window position
// and SDL_GetGlobalMouseState falls back to window-relative coordinates.
// Falls back to the primary display, then to any still-existing display when
// the cached display has been removed, and to an empty rect only when SDL
// reports no usable display at all.
Rect windowDisplayUsableBounds(SDL_Window* window);

}  // namespace pt
