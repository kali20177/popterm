// Popup visibility state machine, independent of SDL.
//
// Every time-dependent entry point takes the current clock value; this module
// never reads a clock itself. That is what makes the whole visibility policy
// (prompt wait, toggle reversal, focus-loss deadline) testable with a mock
// clock. WindowController is the SDL adapter: it supplies the clock and
// applies the returned PresentationFrame to the real window.
#pragma once

#include <cstdint>
#include <optional>

#include "core/Transition.h"
#include "core/Types.h"
#include "core/WindowSpec.h"

namespace pt {

enum class Visibility { Hidden, Showing, Visible, Hiding };

// What the window's platform can actually do. Probed once while the window is
// hidden and constant afterwards, so a failed call can never change the motion
// mid-transition.
struct PresentationCapabilities {
    bool windowAlpha = true;     // SDL_SetWindowOpacity works
    bool windowPosition = true;  // the app may place a toplevel (not Wayland)
    // Whether the adapter animates geometry by resizing the toplevel on every
    // frame. Plain Wayland cannot do that cheaply: SDL turns each resize into
    // compositor configure/geometry roundtrips (and a new Vulkan swapchain).
    // X11 per-frame resizing also churns the Vulkan swapchain and grows its
    // memory. There the scale animation runs as a renderer transform inside a
    // fixed-size window instead.
    bool windowResize = true;
};

// How long a requested show waits for the shell's first output before opening
// the popup anyway. Prompt frameworks repaint a few hundred ms after spawn; an
// empty flash before that looks broken, but a silent command must not keep the
// window hidden forever.
inline constexpr uint64_t kPromptWaitMs = 1200;

// Everything the adapter must apply after a state-machine call. The flags are
// edges: they are true only in the frame that produced them, so the adapter can
// map them 1:1 onto SDL calls and App callbacks.
struct PresentationFrame {
    Rect rect{};                 // window geometry (SDL coordinates)
    float opacity = 0.0f;        // window opacity
    float reveal = 1.0f;         // 0..1, Wipe clip fraction; 1 for other styles
    float slideX = 0.0f;         // content offset as a fraction of the width
    float slideY = 0.0f;         // content offset as a fraction of the height
    float contentCover = 0.0f;   // 0..1, background cover when window alpha is
                                 // unavailable; 0 otherwise
    CrtFrame crt{};              // Crt style only: placeholder picture params
    bool mapped = false;         // window belongs on screen now
    bool apply = false;          // rect/opacity changed and must be pushed
    bool becameVisible = false;  // show settled -> fire onShown
    bool becameHidden = false;   // hide settled -> hide window, fire onHidden
    bool hideDue = false;        // focus-loss delay elapsed; the adapter closes
                                 // settings before hiding
};

// Window geometry the adapter applies for a frame. Platforms that resize the
// toplevel use the frame rect directly. Fixed-window platforms keep the target
// size and origin for a scaled frame (the renderer draws it inside the target
// rect), while an auto edge-placement frame keeps its target size and moves by
// the frame's interpolated origin.
Rect windowGeometryForFrame(const PresentationCapabilities& caps,
                            const PresentationFrame& frame,
                            const Rect& target);

// Whether the frame's terminal scene can contribute any visible pixel. False
// on frames that are fully transparent, clipped away, slid off the logical
// window, or covered by the opaque content cover / CRT placeholder; the app
// then draws only the background and skips building the terminal layer.
bool presentationContentVisible(const PresentationFrame& frame);

class PresentationController {
public:
    // Start from Hidden. Screen bounds and content size are kept, so a reuse
    // does not need to repeat them.
    void reset(const WindowSpec& spec);
    void shutdown();

    // Platform capability input. Probed by the adapter while the window is
    // hidden; changing it only re-derives the resting state.
    void setCapabilities(const PresentationCapabilities& caps);
    const PresentationCapabilities& capabilities() const {
        return capabilities_;
    }

    // Retargets an in-flight transition from its current interpolated state;
    // snaps while Visible (a resize must not look like a slide).
    PresentationFrame setSpec(const WindowSpec& spec, uint64_t nowMs);
    const WindowSpec& spec() const { return spec_; }

    // The active screen's usable area (menu bar / dock / taskbar excluded).
    // Ignored while it is degenerate. A hidden or visible window's resting
    // rect follows the new area; a zoomed window zooms the new display. The
    // returned frame carries apply=true when a visible window's geometry
    // changed and the adapter must push it.
    PresentationFrame setScreenBounds(const Rect& screen);

    // Usable area of the display the pin lives on, pushed by the adapter
    // together with the active screen. A pin is an absolute rect, so a summon
    // must pull it back into its own display, never into the screen under the
    // pointer. An empty rect means "use the active screen". Returns a frame
    // with apply=true when a visible window's clamped geometry moved.
    PresentationFrame setPinnedScreenBounds(const Rect& screen);
    // The absolute pinned rect, even while hidden. The adapter uses it to pick
    // the pin's display.
    Rect pinnedRect() const { return userRect_; }

    PresentationFrame setContentSize(int w, int h, uint64_t nowMs);
    int contentWidth() const { return contentW_; }
    int contentHeight() const { return contentH_; }

    // Pin the window to a user-chosen rect (edge resize or tab-bar drag).
    // While pinned, targetRect() returns that rect instead of the placement
    // rest; the applied rect's size is clamped to the usable screen while
    // contentWidth()/Height() keep the requested content size, and the origin
    // stays absolute. setSpec() clears the pin when placement or margin
    // changes, so those settings visibly take effect; font/padding changes
    // keep the origin and only re-snap the size.
    PresentationFrame setUserRect(const Rect& rect, uint64_t nowMs);
    // Live origin update for a drag; keeps the current size and creates the
    // pin on the first call.
    PresentationFrame setUserOrigin(int x, int y, uint64_t nowMs);
    bool hasUserRect() const { return hasUserRect_; }

    // Zoom (double-click on the tab bar): fill the usable screen area like
    // the green button on macOS, not fullscreen. The frame from before the
    // zoom is kept as the restore pin and restored by clearZoom(). Moving a
    // zoomed window moves the zoom rect; an explicit resize (setUserRect)
    // leaves zoom mode and becomes the new user rect.
    PresentationFrame setZoomRect(const Rect& rect, uint64_t nowMs);
    PresentationFrame clearZoom(uint64_t nowMs);
    bool zoomed() const { return zoomed_; }

    // Immediate show: no-op while Showing/Visible, reverses from the current
    // interpolated frame while Hiding. An explicit show disarms any pending
    // focus-loss auto-hide.
    PresentationFrame show(uint64_t nowMs);

    // User-requested show. When contentReady is false the show is deferred for
    // up to kPromptWaitMs or until tick() sees contentReady, whichever comes
    // first. Crt is the exception: its placeholder picture is exactly what
    // covers the wait, so it opens immediately. A request while already
    // Showing/Visible is a no-op, but every explicit request disarms a pending
    // focus-loss auto-hide.
    PresentationFrame requestShow(uint64_t nowMs, bool contentReady);

    // Hidden/Hiding -> show, Showing/Visible -> hide. A queued prompt-wait
    // show is upgraded to an immediate show: the second press means "now".
    PresentationFrame toggle(uint64_t nowMs, bool contentReady);

    // no-op while Hidden/Hiding; also cancels a queued prompt-wait show. Crt
    // has no hide animation (its placeholder has no meaningful reverse), so
    // hiding settles in this call.
    PresentationFrame hide(uint64_t nowMs);

    // Drop a queued prompt-wait show without touching the current animation
    // (used when there is no session to show).
    void cancelPendingShow();

    // Advance the animation and both deadlines. contentReady is the active
    // tab's first-output flag; it is only consulted while a show is queued.
    PresentationFrame tick(uint64_t nowMs, bool contentReady);

    // Focus-loss auto-hide. delayMs > 0 arms a deadline; expiry only reports
    // hideDue so the adapter can close settings before hiding. The deadline is
    // measured from nowMs, not from the first tick.
    void focusLost(uint64_t nowMs, int delayMs);
    void focusGained();

    // Earliest pending time deadline (prompt-wait expiry or focus-loss hide),
    // or nullopt when the controller needs no timed tick of its own. An
    // in-flight animation still needs frame ticks; the caller schedules those
    // while isAnimating().
    std::optional<uint64_t> nextDeadlineMs() const;

    Visibility visibility() const { return state_; }
    bool isVisible() const { return state_ == Visibility::Visible; }
    bool isAnimating() const {
        return state_ == Visibility::Showing || state_ == Visibility::Hiding;
    }
    bool isPendingShow() const { return pendingShow_; }

    Rect rect() const { return current_.rect; }
    float opacity() const { return current_.opacity; }
    // The rect the window settles at: the placement rest, or the user's pin.
    // App anchors the settings window to it, so the settings open attached to
    // the popup even when the popup is hidden or mid-animation.
    Rect targetRect() const;

private:
    // Re-run the state switch against targetRect(). Shared by every path that
    // changes the resting rect but not the content size.
    PresentationFrame applyTarget(uint64_t nowMs);
    // Scale geometry rendered inside a fixed-size window cannot show an ease
    // overshoot past the target rect.
    bool fixedWindowScaleAnimation() const;
    // Pull a pinned rect fully back into the usable screen. Called when a show
    // starts, not while dragging: a live drag must follow the pointer even if
    // it leaves the screen.
    bool clampUserRectToScreen();
    TransitionEnds hiddenState(const Rect& target) const;
    void fillVisual(PresentationFrame& out) const;
    void startShow(uint64_t nowMs);
    void startHide(uint64_t nowMs);
    // Re-aim an in-flight transition from its current interpolated state.
    void retarget(uint64_t nowMs, const TransitionEnds& to);
    PresentationFrame frame(bool apply) const;

    WindowSpec spec_{};
    PresentationCapabilities capabilities_{};
    Rect screen_{0, 0, 1920, 1080};
    // Empty unless the adapter reported the display the pin lives on.
    Rect pinnedScreen_{};
    int contentW_ = 960;
    int contentH_ = 480;
    // A user-placed rect (resize or drag-move) overrides the placement rest
    // for the rest of the session. Cleared on reset and when placement/margin
    // changes.
    bool hasUserRect_ = false;
    Rect userRect_{};
    // Title-bar zoom: target the usable screen area. zoomRect_ may have been
    // moved while zoomed; the user rect above is the restore frame.
    bool zoomed_ = false;
    Rect zoomRect_{};
    Visibility state_ = Visibility::Hidden;
    Transition transition_{};
    TransitionEnds current_{};
    bool pendingShow_ = false;
    uint64_t pendingShowDeadlineMs_ = 0;
    // A separate flag keeps nowMs == 0 a valid deadline (tests start their
    // mock clock at zero).
    bool hideDeadlineSet_ = false;
    uint64_t hideDeadlineMs_ = 0;
    // Crt pattern source: the seed is fixed when the show starts (one pattern
    // per summon) and the frame index advances with every animated tick.
    uint32_t crtSeed_ = 1;
    uint32_t crtFrame_ = 0;
};

}  // namespace pt
