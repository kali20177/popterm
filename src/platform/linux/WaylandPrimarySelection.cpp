#include "platform/linux/WaylandPrimarySelection.h"

#include <SDL3/SDL.h>
#include <wayland-client.h>

#include <cstring>

namespace pt {
namespace {

// zwp_primary_selection_device_manager_v1 is the protocol SDL's clipboard
// module binds to serve primary selection on Wayland. We only check that the
// global exists; no generated protocol header is required.
constexpr const char* kPrimarySelectionManager =
    "zwp_primary_selection_device_manager_v1";

void onGlobal(void* data, wl_registry* /*registry*/, uint32_t /*name*/,
              const char* interface, uint32_t /*version*/) {
    auto* found = static_cast<bool*>(data);
    if (interface &&
        std::strcmp(interface, kPrimarySelectionManager) == 0) {
        *found = true;
    }
}

void onGlobalRemove(void* /*data*/, wl_registry* /*registry*/,
                    uint32_t /*name*/) {}

constexpr wl_registry_listener kRegistryListener = {
    .global = onGlobal,
    .global_remove = onGlobalRemove,
};

}  // namespace

bool waylandPrimarySelectionAvailable(SDL_Window* window) {
    if (!window) return false;
    const SDL_PropertiesID props = SDL_GetWindowProperties(window);
    auto* display = static_cast<wl_display*>(SDL_GetPointerProperty(
        props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr));
    if (!display) return false;
    wl_registry* registry = wl_display_get_registry(display);
    if (!registry) return false;
    bool found = false;
    wl_registry_add_listener(registry, &kRegistryListener, &found);
    const int result = wl_display_roundtrip(display);
    wl_registry_destroy(registry);
    return result >= 0 && found;
}

}  // namespace pt
