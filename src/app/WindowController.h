// SDL adapter for the popup window.
//
// The visibility policy lives in PresentationController; this class only
// supplies the clock (SDL_GetTicks) and maps the returned PresentationFrame
// onto SDL_Window calls. Keeping the clock at this boundary is what lets the
// state machine be tested without SDL.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>

#include "app/PresentationController.h"
#include "core/Types.h"
#include "core/WindowSpec.h"

struct SDL_Window;

namespace pt {

class WindowController {
public:
    WindowController();
    ~WindowController();

    bool init(SDL_Window* window, const WindowSpec& spec);
    void shutdown();

    void setSpec(const WindowSpec& spec);
    const WindowSpec& spec() const;

    // Whether the platform can honor WindowSpec::alwaysOnTop. Plain Wayland
    // returns false; the adapter then skips SDL_SetWindowAlwaysOnTop entirely
    // instead of treating its silent no-op as success.
    void setAlwaysOnTopSupported(bool supported);

    // The active screen's usable area (excludes menu bar / taskbar / dock).
    void setScreenBoundsProvider(std::function<Rect()> provider);
    // Usable area of the display that holds the given rect. A pinned window is
    // pulled back into its own display, not into the screen under the pointer.
    void setUserRectScreenProvider(std::function<Rect(const Rect&)> provider);
    // Re-query the active display's usable area (display added/removed/moved
    // or usable bounds changed) and apply any resulting visible geometry.
    void refreshScreenBounds();
    // Re-query the usable area of the pin's own display after a display
    // change; updates a visible window's clamped geometry.
    void refreshPinnedScreenBounds();

    // Content size derived from the renderer metrics.
    void setContentSize(int w, int h);
    int contentWidth() const;
    int contentHeight() const;

    // Record the minimum, then grow the window if it is below it; later user
    // resizes respect the minimum. Static because App needs it during startup,
    // before this adapter is initialised; call it before recomputing the grid.
    static bool enforceMinimumContentSize(SDL_Window* window, int w, int h);

    // Pin/update the rect the user chose (edge resize, or every step of a
    // tab-bar drag). Size is clamped to the screen; the origin stays absolute.
    void setUserRect(const Rect& rect);
    void moveTo(int x, int y);

    // Double-click zoom: fill the usable area of the display the window lives
    // on, or restore the pre-zoom frame. Returns true when the window is now
    // zoomed. This is the green-button style zoom, not SDL/macOS fullscreen.
    bool toggleZoom();
    bool zoomed() const { return pc_.zoomed(); }

    // Returns true when the toggle started hiding the window; App then runs its
    // own hide bookkeeping (hover/press state belongs to the visible UI).
    bool toggle(bool contentReady);
    void show();
    // Show on behalf of a user request; contentReady is the active tab's
    // first-output flag. Without it the show waits for the prompt.
    void requestShow(bool contentReady);
    void hide();
    // Drop a queued prompt-wait show (e.g. there is no session to show).
    void cancelPendingShow();

    // Advance animation. Call once per frame with SDL_GetTicks(). The returned
    // frame carries the reveal/cover values the renderer needs for the
    // render-level styles.
    PresentationFrame tick(uint64_t nowMs, bool contentReady);

    // Focus-loss auto-hide. The controller records the deadline; the adapter
    // exposes it through takeHideDue() so App can close settings before hiding.
    void focusLost(uint64_t nowMs, int delayMs);
    void focusGained();
    bool takeHideDue();

    Visibility visibility() const { return pc_.visibility(); }
    bool isVisible() const { return pc_.isVisible(); }
    bool isAnimating() const { return pc_.isAnimating(); }
    // True while a show is queued behind the shell's first output (or the
    // prompt-wait deadline). App uses this to keep the tray deferred until a
    // frame actually needs painting on a hidden start.
    bool isPendingShow() const { return pc_.isPendingShow(); }
    // Earliest timed deadline inside the controller, or nullopt. Animations
    // are frame-paced by isAnimating() instead.
    std::optional<uint64_t> nextDeadlineMs() const {
        return pc_.nextDeadlineMs();
    }

    Rect rect() const { return pc_.rect(); }
    // The resting rect the popup will settle at, even while hidden or
    // animating. The settings window centres on it.
    Rect targetRect() const { return pc_.targetRect(); }
    float opacity() const { return pc_.opacity(); }
    const PresentationCapabilities& capabilities() const {
        return pc_.capabilities();
    }

    // Called after the hide animation finished (window already hidden).
    std::function<void()> onHidden;
    // Called when the window becomes visible enough to render.
    std::function<void()> onShown;

private:
    void apply(const PresentationFrame& frame);
    void applyGeometry(const Rect& rect, float opacity);

    SDL_Window* window_ = nullptr;
    PresentationController pc_{};
    std::function<Rect()> screenBounds_;
    std::function<Rect(const Rect&)> userRectScreen_;
    bool appliedVisible_ = false;
    bool hideDue_ = false;
    bool alwaysOnTopSupported_ = true;
    // One-way capability latches: once SDL rejects raising the window or
    // changing its opacity, stop retrying for this window and log once. They
    // are per instance and per window, not per spec, and init() clears them.
    bool alwaysOnTopUnsupported_ = false;
    bool opacityUnsupported_ = false;
};

}  // namespace pt
