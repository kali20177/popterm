#include "platform/linux/WaylandActivation.h"

#include <SDL3/SDL.h>
#include <wayland-client.h>

#include <cerrno>
#include <cstring>
#include <string>

#include "core/Log.h"
#include "platform/PlatformStartup.h"

namespace pt {
namespace {

// xdg-activation-v1 is a staging protocol; the project does not depend on
// wayland-protocols headers, so the two interface tables needed to bind the
// global and marshal activate are defined here (matching xdg-activation-v1's
// generated client code).
constexpr uint32_t kXdgActivationDestroy = 0;
constexpr uint32_t kXdgActivationActivate = 2;

extern const wl_interface xdgActivationTokenV1Interface;

const wl_interface* kXdgActivationV1Types[] = {
    nullptr,
    &xdgActivationTokenV1Interface,
    nullptr,
    &wl_surface_interface,
    nullptr,
    &wl_seat_interface,
    &wl_surface_interface,
};

const wl_message kXdgActivationV1Requests[] = {
    {"destroy", "", kXdgActivationV1Types + 0},
    {"get_activation_token", "n", kXdgActivationV1Types + 1},
    {"activate", "so", kXdgActivationV1Types + 2},
};

const wl_interface xdgActivationV1Interface = {
    "xdg_activation_v1",
    1,
    3,
    kXdgActivationV1Requests,
    0,
    nullptr,
};

const wl_message kXdgActivationTokenV1Requests[] = {
    {"set_serial", "uo", kXdgActivationV1Types + 4},
    {"set_app_id", "s", kXdgActivationV1Types + 0},
    {"set_surface", "o", kXdgActivationV1Types + 6},
    {"commit", "", kXdgActivationV1Types + 0},
    {"destroy", "", kXdgActivationV1Types + 0},
};

const wl_message kXdgActivationTokenV1Events[] = {
    {"done", "s", kXdgActivationV1Types + 0},
};

const wl_interface xdgActivationTokenV1Interface = {
    "xdg_activation_token_v1",
    1,
    5,
    kXdgActivationTokenV1Requests,
    1,
    kXdgActivationTokenV1Events,
};

bool usableToken(std::string_view token) {
    if (token.empty() || token.size() > 4096) return false;
    for (char c : token) {
        const unsigned char ch = static_cast<unsigned char>(c);
        if (ch < 0x20 || ch == 0x7f) return false;
    }
    return true;
}

}  // namespace

struct WaylandActivation::Impl {
    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    wl_proxy* activation = nullptr;
    uint32_t activationName = 0;

    ~Impl() { destroy(); }

    void destroy() {
        if (activation) {
            wl_proxy_marshal_flags(activation, kXdgActivationDestroy, nullptr,
                                   wl_proxy_get_version(activation),
                                   WL_MARSHAL_FLAG_DESTROY);
            activation = nullptr;
        }
        activationName = 0;
        if (registry) {
            wl_registry_destroy(registry);
            registry = nullptr;
        }
        display = nullptr;
    }

    bool available() const { return display && registry; }

    static void onGlobal(void* data, wl_registry* registry, uint32_t name,
                         const char* interface, uint32_t version) {
        auto* self = static_cast<Impl*>(data);
        if (self->activation || interface == nullptr || version < 1 ||
            std::strcmp(interface, xdgActivationV1Interface.name) != 0) {
            return;
        }
        self->activation = static_cast<wl_proxy*>(wl_registry_bind(
            registry, name, &xdgActivationV1Interface, 1));
        if (self->activation) self->activationName = name;
    }

    static void onGlobalRemove(void* data, wl_registry* /*registry*/,
                               uint32_t name) {
        auto* self = static_cast<Impl*>(data);
        if (!self->activation || name != self->activationName) return;
        wl_proxy_destroy(self->activation);
        self->activation = nullptr;
        self->activationName = 0;
    }

    static constexpr wl_registry_listener kRegistryListener = {
        .global = onGlobal,
        .global_remove = onGlobalRemove,
    };
};

WaylandActivation::WaylandActivation(SDL_Window* window)
    : impl_(std::make_unique<Impl>()) {
    if (!window) return;
    const SDL_PropertiesID props = SDL_GetWindowProperties(window);
    impl_->display = static_cast<wl_display*>(SDL_GetPointerProperty(
        props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr));
    if (!impl_->display) return;
    impl_->registry = wl_display_get_registry(impl_->display);
    if (!impl_->registry) return;
    wl_registry_add_listener(impl_->registry, &Impl::kRegistryListener,
                             impl_.get());
    if (wl_display_roundtrip(impl_->display) < 0) {
        logWarn("wayland: xdg-activation registry query failed");
        impl_->destroy();
    }
}

WaylandActivation::~WaylandActivation() = default;

bool WaylandActivation::available() const {
    return impl_ && impl_->available();
}

bool WaylandActivation::protocolBound() const {
    return impl_ && impl_->activation != nullptr;
}

ActivationOutcome WaylandActivation::activate(SDL_Window* window,
                                              std::string_view token) {
    if (!impl_ || !impl_->available() || !impl_->activation || !window ||
        !usableToken(token)) {
        return ActivationOutcome::Unavailable;
    }
    const SDL_PropertiesID props = SDL_GetWindowProperties(window);
    auto* surface = static_cast<wl_surface*>(SDL_GetPointerProperty(
        props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr));
    const bool hasXdgSurface =
        SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_XDG_SURFACE_POINTER,
                               nullptr) != nullptr;
    const bool hasToplevel =
        SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_XDG_TOPLEVEL_POINTER,
                               nullptr) != nullptr;
    if (!waylandActivationTargetReady(surface != nullptr, hasXdgSurface,
                                      hasToplevel)) {
        return ActivationOutcome::NotReady;
    }

    const std::string copy(token);
    wl_proxy_marshal_flags(impl_->activation, kXdgActivationActivate, nullptr,
                           wl_proxy_get_version(impl_->activation), 0,
                           copy.c_str(), surface);
    if (wl_display_flush(impl_->display) < 0 && errno != EAGAIN) {
        logWarn("wayland: xdg_activation.activate flush failed");
        return ActivationOutcome::Unavailable;
    }
    return ActivationOutcome::Sent;
}

}  // namespace pt
