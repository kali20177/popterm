// Native Wayland primary-selection protocol probe.
#pragma once

struct SDL_Window;

namespace pt {

// Probes SDL's Wayland display registry for the
// zwp_primary_selection_device_manager_v1 global. Returns false when the
// window has no Wayland display, the registry cannot be created, the
// roundtrip fails, or the compositor does not advertise the protocol.
bool waylandPrimarySelectionAvailable(SDL_Window* window);

}  // namespace pt
