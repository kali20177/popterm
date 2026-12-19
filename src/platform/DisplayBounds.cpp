#include "platform/DisplayBounds.h"

#include <SDL3/SDL.h>

#include <vector>

namespace pt {
namespace {

Rect usableBoundsOf(SDL_DisplayID display) {
    SDL_Rect bounds{};
    if (display == 0 || !SDL_GetDisplayUsableBounds(display, &bounds)) {
        return Rect{};
    }
    // SDL coordinates share their origin with SDL_SetWindowPosition, which is
    // the space the window controller works in.
    return Rect{bounds.x, bounds.y, bounds.w, bounds.h};
}

SDL_DisplayID displayUnderPointer() {
    float mouseX = 0.0f;
    float mouseY = 0.0f;
    SDL_GetGlobalMouseState(&mouseX, &mouseY);
    const SDL_Point point = {static_cast<int>(mouseX), static_cast<int>(mouseY)};
    SDL_DisplayID display = SDL_GetDisplayForPoint(&point);
    return display != 0 ? display : SDL_GetPrimaryDisplay();
}

}  // namespace

Rect windowDisplayUsableBounds(SDL_Window* window) {
    SDL_DisplayID display =
        window != nullptr ? SDL_GetDisplayForWindow(window) : 0;
    if (display == 0) display = SDL_GetPrimaryDisplay();
    const Rect preferred = usableBoundsOf(display);
    if (preferred.w > 0 && preferred.h > 0) return preferred;

    // SDL can keep a removed output's ID as the window's display (a Wayland
    // output that disappeared before SDL updated its cached ID), so the query
    // above comes back empty even though other displays still exist. Fall
    // back to the primary, then to any remaining display instead of letting
    // the caller hit its hard-coded size fallback.
    const Rect primary = usableBoundsOf(SDL_GetPrimaryDisplay());
    if (primary.w > 0 && primary.h > 0) return primary;

    int count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&count);
    std::vector<Rect> usable;
    if (displays && count > 0) {
        usable.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            usable.push_back(usableBoundsOf(displays[i]));
        }
    }
    if (displays) SDL_free(displays);
    return resolveDisplayUsableBounds(preferred, primary, usable);
}

Rect displayUsableBoundsContaining(const Rect& rect) {
    int count = 0;
    SDL_DisplayID* displays = SDL_GetDisplays(&count);
    if (!displays || count <= 0) {
        if (displays) SDL_free(displays);
        return Rect{};
    }

    std::vector<Rect> usable(static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
        usable[static_cast<std::size_t>(i)] = usableBoundsOf(displays[i]);
    }
    const int best = bestDisplayIndex(rect, usable);
    const SDL_DisplayID bestDisplay =
        best >= 0 ? displays[best] : SDL_DisplayID{0};
    SDL_free(displays);

    if (bestDisplay != 0) return usableBoundsOf(bestDisplay);
    // The rect is on no display: give the caller somewhere usable to land.
    return usableBoundsOf(displayUnderPointer());
}

}  // namespace pt
