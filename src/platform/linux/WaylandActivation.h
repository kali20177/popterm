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
    // xdg_activation_v1 global may still appear later; activate() reports
    // whether it could actually send a request.
    bool available() const;

    // Sends xdg_activation_v1.activate with `token` and `window`'s surface.
    // Returns false when the token is empty or malformed, the window has no
    // Wayland surface, or the protocol objects are unavailable, so the caller
    // can fall back to SDL_RaiseWindow.
    bool activate(SDL_Window* window, std::string_view token);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
