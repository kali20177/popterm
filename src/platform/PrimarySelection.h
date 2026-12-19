// Primary-selection availability of the active display backend.
//
// SDL_GetPrimarySelectionText()/SDL_SetPrimarySelectionText() are not a
// capability probe: on a platform without the concept (macOS, or native
// Wayland without zwp_primary_selection_device_manager_v1) SDL silently keeps
// an in-process string and reports success. The app asks this probe instead so
// it can fall back to the ordinary clipboard.
#pragma once

struct SDL_Window;

namespace pt {

// True when the current video backend has an OS-managed primary selection.
// X11/XWayland always does; native Wayland is probed lazily through SDL's
// wl_display registry on `window`, so `window` must be the created SDL window
// (null returns false). macOS and headless drivers return false.
bool platformPrimarySelectionAvailable(SDL_Window* window);

}  // namespace pt
