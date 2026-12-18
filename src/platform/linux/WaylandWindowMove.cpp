#include "platform/linux/WaylandWindowMove.h"

#include <SDL3/SDL.h>
#include <wayland-client.h>

#include <cerrno>
#include <cstring>

#include "core/Log.h"

namespace pt {
namespace {

// Linux evdev BTN_LEFT, the code Wayland's wl_pointer.button reports.
constexpr uint32_t kBtnLeft = 0x110;

// xdg_toplevel.move is request 5 in the stable xdg-shell protocol. We do not
// need the generated xdg-shell header: move creates no new object, so the
// generic proxy marshal is enough and the build stays independent of
// wayland-protocols.
constexpr uint32_t kXdgToplevelMove = 5;

}  // namespace

struct WaylandWindowMove::Impl {
    wl_display* display = nullptr;
    wl_registry* registry = nullptr;
    wl_seat* seat = nullptr;
    wl_pointer* pointer = nullptr;
    uint32_t seatName = 0;
    bool disabled = false;

    // Latest pointer focus and left press. The serial comes from the press,
    // which is what the compositor validates for an interactive move.
    wl_surface* focusSurface = nullptr;
    wl_surface* pressSurface = nullptr;
    uint32_t pressSerial = 0;
    bool leftDown = false;

    ~Impl() { disable(); }

    void disable() {
        destroySeat();
        if (registry) {
            wl_registry_destroy(registry);
            registry = nullptr;
        }
        disabled = true;
    }

    void destroyPointer() {
        if (pointer) {
            if (wl_pointer_get_version(pointer) >= WL_POINTER_RELEASE_SINCE_VERSION) {
                wl_pointer_release(pointer);
            } else {
                wl_pointer_destroy(pointer);
            }
            pointer = nullptr;
        }
        focusSurface = nullptr;
        pressSurface = nullptr;
        pressSerial = 0;
        leftDown = false;
    }

    void destroySeat() {
        destroyPointer();
        if (seat) {
            wl_seat_destroy(seat);
            seat = nullptr;
        }
        seatName = 0;
    }

    bool attached() const {
        return waylandMoveAttached(display != nullptr, registry != nullptr,
                                   disabled);
    }

    bool available() const {
        // Headless sessions can advertise zero capabilities at startup and
        // gain a pointer later (for example when a remote-desktop virtual
        // pointer attaches); the capability listener creates the wl_pointer.
        return waylandMoveAvailable(attached(), seat != nullptr,
                                    pointer != nullptr);
    }

    static void onEnter(void* data, wl_pointer* /*pointer*/, uint32_t /*serial*/,
                        wl_surface* surface, wl_fixed_t /*sx*/,
                        wl_fixed_t /*sy*/) {
        auto* self = static_cast<Impl*>(data);
        self->focusSurface = surface;
    }

    static void onLeave(void* data, wl_pointer* /*pointer*/, uint32_t /*serial*/,
                        wl_surface* surface) {
        auto* self = static_cast<Impl*>(data);
        if (self->focusSurface == surface) self->focusSurface = nullptr;
    }

    static void onMotion(void* /*data*/, wl_pointer* /*pointer*/,
                         uint32_t /*time*/, wl_fixed_t /*sx*/,
                         wl_fixed_t /*sy*/) {}

    static void onButton(void* data, wl_pointer* /*pointer*/, uint32_t serial,
                         uint32_t /*time*/, uint32_t button, uint32_t state) {
        auto* self = static_cast<Impl*>(data);
        if (button != kBtnLeft) return;
        if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
            self->leftDown = true;
            self->pressSerial = serial;
            self->pressSurface = self->focusSurface;
        } else {
            self->leftDown = false;
            self->pressSerial = 0;
        }
    }

    static void onAxis(void* /*data*/, wl_pointer* /*pointer*/,
                       uint32_t /*time*/, uint32_t /*axis*/,
                       wl_fixed_t /*value*/) {}

    // Wayland versions after v3 append listener slots; zero-initialize the
    // whole table so newer headers do not trigger missing-initializer warnings
    // and v3 events never touch the trailing callbacks.
    static const wl_pointer_listener& pointerListener() {
        static const wl_pointer_listener listener = [] {
            wl_pointer_listener table{};
            table.enter = onEnter;
            table.leave = onLeave;
            table.motion = onMotion;
            table.button = onButton;
            table.axis = onAxis;
            return table;
        }();
        return listener;
    }

    static void onSeatCapabilities(void* data, wl_seat* seat,
                                   uint32_t capabilities) {
        auto* self = static_cast<Impl*>(data);
        if ((capabilities & WL_SEAT_CAPABILITY_POINTER) == 0) {
            self->destroyPointer();
            return;
        }
        if (self->pointer || !seat) return;
        self->pointer = wl_seat_get_pointer(seat);
        if (!self->pointer) return;
        wl_pointer_add_listener(self->pointer, &pointerListener(), self);
    }

    static void onSeatName(void* /*data*/, wl_seat* /*seat*/,
                           const char* /*name*/) {}

    static const wl_seat_listener& seatListener() {
        static const wl_seat_listener listener = [] {
            wl_seat_listener table{};
            table.capabilities = onSeatCapabilities;
            table.name = onSeatName;
            return table;
        }();
        return listener;
    }

    static void onGlobal(void* data, wl_registry* registry, uint32_t name,
                         const char* interface, uint32_t version) {
        auto* self = static_cast<Impl*>(data);
        if (self->seat ||
            std::strcmp(interface, wl_seat_interface.name) != 0) {
            return;
        }
        // Version 3 keeps the pointer event set to enter/leave/motion/button/
        // axis while adding wl_pointer.release for capability removal.
        const uint32_t seatVersion = version < 3 ? version : 3;
        self->seat = static_cast<wl_seat*>(wl_registry_bind(
            registry, name, &wl_seat_interface, seatVersion));
        if (!self->seat) return;
        self->seatName = name;
        wl_seat_add_listener(self->seat, &seatListener(), self);
    }

    static void onGlobalRemove(void* data, wl_registry* /*registry*/,
                               uint32_t name) {
        auto* self = static_cast<Impl*>(data);
        if (self->seat && name == self->seatName) self->destroySeat();
    }

    static constexpr wl_registry_listener kRegistryListener = {
        .global = onGlobal,
        .global_remove = onGlobalRemove,
    };
};

WaylandWindowMove::WaylandWindowMove(SDL_Window* window)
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
    // The window is hidden at this point. The first roundtrip resolves the
    // registry globals and binds the seat; the second waits for the seat's
    // capabilities before the first pointer event can arrive.
    bool failed = wl_display_roundtrip(impl_->display) < 0;
    if (!failed && impl_->seat) {
        failed = wl_display_roundtrip(impl_->display) < 0;
    }
    if (failed) {
        logWarn("wayland: window move seat query failed");
        impl_->disable();
    }
}

WaylandWindowMove::~WaylandWindowMove() = default;

bool WaylandWindowMove::attached() const {
    return impl_ && impl_->attached();
}

bool WaylandWindowMove::available() const {
    return impl_ && impl_->available();
}

bool WaylandWindowMove::start(SDL_Window* window) {
    if (!impl_ || !impl_->available() || !impl_->pointer || !window) {
        return false;
    }
    if (!impl_->leftDown || impl_->pressSerial == 0 ||
        impl_->pressSurface == nullptr) {
        return false;
    }
    const SDL_PropertiesID props = SDL_GetWindowProperties(window);
    auto* surface = static_cast<wl_surface*>(SDL_GetPointerProperty(
        props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr));
    auto* toplevel = SDL_GetPointerProperty(
        props, SDL_PROP_WINDOW_WAYLAND_XDG_TOPLEVEL_POINTER, nullptr);
    if (!surface || !toplevel || surface != impl_->pressSurface) return false;

    auto* proxy = static_cast<wl_proxy*>(toplevel);
    wl_proxy_marshal_flags(proxy, kXdgToplevelMove, nullptr,
                           wl_proxy_get_version(proxy), 0, impl_->seat,
                           impl_->pressSerial);
    // One move per press; a second request on the same serial would be
    // rejected by compositors that track interactive grabs.
    impl_->pressSerial = 0;
    if (wl_display_flush(impl_->display) < 0 && errno != EAGAIN) {
        logWarn("wayland: xdg_toplevel.move flush failed");
        impl_->disable();
        return false;
    }
    return true;
}

}  // namespace pt
