// Wayland interactive window move for SDL's toplevels.
//
// SDL's Wayland backend can ask the compositor to move a toplevel, but only
// through its hit-test callback, which consumes the press and with it any tab
// click or double-click zoom in the same region. Instead this helper watches
// the seat's pointer through its own wl_pointer proxy, remembers the serial of
// the latest left press on a surface, and lets the app request
// xdg_toplevel.move after its own drag threshold while still receiving the
// press for click handling.
#pragma once

#include <memory>

struct SDL_Window;

namespace pt {

class WaylandWindowMove {
public:
    // `window` must be an SDL window created by the Wayland video backend.
    explicit WaylandWindowMove(SDL_Window* window);
    ~WaylandWindowMove();

    WaylandWindowMove(const WaylandWindowMove&) = delete;
    WaylandWindowMove& operator=(const WaylandWindowMove&) = delete;

    // True when the display and seat are bound. The pointer is created lazily
    // from the seat's capability events, so a headless seat that gains a
    // pointer after startup can still use the helper.
    bool available() const;

    // Requests xdg_toplevel.move for `window` using the latest left press on
    // its surface. Returns false when no pointer capability is currently
    // present, the press is gone, not on that window, or the compositor
    // protocol objects are unavailable.
    bool start(SDL_Window* window);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
