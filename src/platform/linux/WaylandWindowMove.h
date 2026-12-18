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

// Pure lifecycle predicates for the helper, exposed so unit tests can cover
// the late-seat path without a compositor. A helper stays attached without a
// seat so a seat global that appears later is still bound; it is available
// for moves only while a seat and its pointer capability are present.
inline bool waylandMoveAttached(bool hasDisplay, bool hasRegistry,
                                bool disabled) {
    return hasDisplay && hasRegistry && !disabled;
}

inline bool waylandMoveAvailable(bool attached, bool hasSeat, bool hasPointer) {
    return attached && hasSeat && hasPointer;
}

class WaylandWindowMove {
public:
    // `window` must be an SDL window created by the Wayland video backend.
    explicit WaylandWindowMove(SDL_Window* window);
    ~WaylandWindowMove();

    WaylandWindowMove(const WaylandWindowMove&) = delete;
    WaylandWindowMove& operator=(const WaylandWindowMove&) = delete;

    // True while the helper is attached to SDL's display and registry. It
    // stays true even when no seat global exists yet, so a seat that appears
    // later is bound without recreating the helper.
    bool attached() const;

    // True when a seat is bound and its pointer capability is present, i.e.
    // a compositor move request can be sent right now. Changes dynamically as
    // seat globals and capabilities arrive or are removed.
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
