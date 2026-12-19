// xdg-activation-v1 window activation for SDL's Wayland toplevels.
//
// SDL_RaiseWindow builds its own activation token from the last pointer press.
// A GlobalShortcuts portal activation carries a token issued by the desktop
// for the shortcut press instead; sending that token back through
// xdg_activation_v1.activate is what lets the compositor hand focus to the
// summoned window.
#pragma once

#include <memory>
#include <string_view>

#include "platform/IPlatform.h"

struct SDL_Window;

namespace pt {

class WaylandActivation {
public:
    // `window` must be an SDL window created by the Wayland video backend.
    explicit WaylandActivation(SDL_Window* window);
    ~WaylandActivation();

    WaylandActivation(const WaylandActivation&) = delete;
    WaylandActivation& operator=(const WaylandActivation&) = delete;

    // True while the helper is attached to SDL's display and registry. The
    // xdg_activation_v1 global may still appear later; protocolBound() is the
    // runtime check used for capabilities().xdgActivation.
    bool available() const;

    // True while xdg_activation_v1 is actually bound from the registry. False
    // when the compositor does not expose it (or removed the global).
    bool protocolBound() const;

    // Sends xdg_activation_v1.activate with `token` and `window`'s surface
    // once the window owns a wl_surface and xdg_toplevel role. Returns Sent
    // when the request was marshalled, NotReady when the window's xdg_toplevel
    // is not created yet (for example a hidden child window whose show SDL
    // delayed), and Unavailable when the token/protocol/window cannot be used
    // so the caller can fall back to a best-effort raise.
    ActivationOutcome activate(SDL_Window* window, std::string_view token);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
