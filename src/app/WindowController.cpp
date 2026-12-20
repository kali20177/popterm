#include "app/WindowController.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/Log.h"
#include "core/WindowHitTest.h"

namespace pt {
namespace {

constexpr Rect kFallbackScreen{0, 0, 1920, 1080};
// Window property that hands the hit-test callback its controller. SDL3
// removed SDL_SetWindowData in favour of per-window properties.
constexpr const char* kHitTestProperty = "popterm.window_controller";

Rect resolveScreen(const std::function<Rect()>& provider) {
    if (provider) {
        const Rect r = provider();
        if (r.w > 0 && r.h > 0) return r;
    }
    return kFallbackScreen;
}

// Probe the two window-level capabilities while the window is still hidden.
// Call results, not driver names, decide alpha (Wayland supports it when the
// compositor exposes wp_alpha_modifier_v1). Positioning is the one exception:
// the protocol forbids placing a toplevel, so Wayland is always a no.
PresentationCapabilities probeCapabilities(SDL_Window* window,
                                           const WindowSpec& spec) {
    PresentationCapabilities caps;
    caps.windowAlpha = SDL_SetWindowOpacity(window, spec.opacity);

    const char* driver = SDL_GetCurrentVideoDriver();
    const bool wayland =
        driver != nullptr && SDL_strcmp(driver, "wayland") == 0;
    caps.windowPosition = !wayland;
    // Wayland toplevel sizes are compositor-owned; animating them through
    // SDL_SetWindowSize stalls presentation and churns the Vulkan swapchain.
    // Keep this independent of whether the position probe below succeeds.
    caps.windowResize = !wayland;
    if (caps.windowPosition) {
        int x = 0;
        int y = 0;
        caps.windowPosition =
            SDL_GetWindowPosition(window, &x, &y) &&
            SDL_SetWindowPosition(window, x, y);
    }
    return caps;
}

}  // namespace

WindowController::WindowController() = default;

WindowController::~WindowController() = default;

bool WindowController::init(SDL_Window* window, const WindowSpec& spec) {
    if (!window) {
        logError("WindowController: init with null window");
        return false;
    }
    window_ = window;
    appliedVisible_ = false;
    hideDue_ = false;
    // A new window may belong to a platform or compositor that does support
    // these, so the capability latches start clean for every session.
    alwaysOnTopUnsupported_ = false;
    opacityUnsupported_ = false;
    pc_.setScreenBounds(resolveScreen(screenBounds_));
    pc_.reset(spec);

    // Both probes happen before the window is ever shown, so they cannot
    // flicker or move a visible popup.
    const PresentationCapabilities caps = probeCapabilities(window, spec);
    pc_.setCapabilities(caps);
    logInfo("animation: style {}, window alpha {}, window position {}",
            animationStyleName(spec.animation.style),
            caps.windowAlpha ? "yes" : "no",
            caps.windowPosition ? "yes" : "no");

    // Resize edges for the frameless window. Cocoa ignores the RESIZE_*
    // results and lets AppKit's native edge tracking do the work; X11 and
    // Wayland turn them into a window-manager resize. NORMAL elsewhere: the
    // tab bar is moved by App, not by returning DRAGGABLE.
    SDL_SetPointerProperty(SDL_GetWindowProperties(window_), kHitTestProperty,
                           this);
    if (!SDL_SetWindowHitTest(
            window_,
            [](SDL_Window* win, const SDL_Point* area,
               void*) -> SDL_HitTestResult {
                const SDL_PropertiesID props = SDL_GetWindowProperties(win);
                auto* self = static_cast<WindowController*>(
                    SDL_GetPointerProperty(props, kHitTestProperty, nullptr));
                if (!self || !area ||
                    self->visibility() != Visibility::Visible) {
                    return SDL_HITTEST_NORMAL;
                }
                int w = 0;
                int h = 0;
                if (!SDL_GetWindowSize(win, &w, &h)) {
                    return SDL_HITTEST_NORMAL;
                }
                switch (windowHitZone(w, h, area->x, area->y, kResizeEdgePx,
                                      kResizeCornerPx)) {
                    case WindowHitZone::Left:
                        return SDL_HITTEST_RESIZE_LEFT;
                    case WindowHitZone::Right:
                        return SDL_HITTEST_RESIZE_RIGHT;
                    case WindowHitZone::Top:
                        return SDL_HITTEST_RESIZE_TOP;
                    case WindowHitZone::Bottom:
                        return SDL_HITTEST_RESIZE_BOTTOM;
                    case WindowHitZone::TopLeft:
                        return SDL_HITTEST_RESIZE_TOPLEFT;
                    case WindowHitZone::TopRight:
                        return SDL_HITTEST_RESIZE_TOPRIGHT;
                    case WindowHitZone::BottomLeft:
                        return SDL_HITTEST_RESIZE_BOTTOMLEFT;
                    case WindowHitZone::BottomRight:
                        return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
                    case WindowHitZone::None:
                        break;
                }
                return SDL_HITTEST_NORMAL;
            },
            nullptr)) {
        logWarn("WindowController: SDL_SetWindowHitTest failed: {}",
                SDL_GetError());
    }
    return true;
}

void WindowController::shutdown() {
    if (window_) {
        SDL_SetWindowHitTest(window_, nullptr, nullptr);
        SDL_SetPointerProperty(SDL_GetWindowProperties(window_),
                               kHitTestProperty, nullptr);
    }
    window_ = nullptr;
    screenBounds_ = nullptr;
    onShown = nullptr;
    onHidden = nullptr;
    appliedVisible_ = false;
    hideDue_ = false;
    alwaysOnTopUnsupported_ = false;
    opacityUnsupported_ = false;
    pc_.shutdown();
}

void WindowController::setSpec(const WindowSpec& spec) {
    // Deliberately no capability latch reset: a failed raise/opacity call is
    // a property of the window and its platform, not of the specification, so
    // changing settings must not re-trigger the same warning every time.
    refreshScreenBounds();
    apply(pc_.setSpec(spec, SDL_GetTicks()));
}

const WindowSpec& WindowController::spec() const { return pc_.spec(); }

void WindowController::setAlwaysOnTopSupported(bool supported) {
    alwaysOnTopSupported_ = supported;
}

void WindowController::setScreenBoundsProvider(
    std::function<Rect()> provider) {
    screenBounds_ = std::move(provider);
}

void WindowController::setUserRectScreenProvider(
    std::function<Rect(const Rect&)> provider) {
    userRectScreen_ = std::move(provider);
}

void WindowController::setContentSize(int w, int h) {
    refreshScreenBounds();
    // The display holding a pin can change under a compositor-owned window
    // (Wayland moves across outputs); clamp against the current display.
    refreshPinnedScreenBounds();
    apply(pc_.setContentSize(std::max(1, w), std::max(1, h),
                             SDL_GetTicks()));
}

bool WindowController::enforceMinimumContentSize(SDL_Window* window, int w,
                                                 int h) {
    if (!window) return false;
    w = std::max(1, w);
    h = std::max(1, h);
    bool ok = SDL_SetWindowMinimumSize(window, w, h);
    // The minimum does not resize the window that is already too small (a
    // tiny configured width/height, or a font change that grew the grid).
    int currentW = 0;
    int currentH = 0;
    if (SDL_GetWindowSize(window, &currentW, &currentH) &&
        (currentW < w || currentH < h)) {
        ok = SDL_SetWindowSize(window, std::max(currentW, w),
                               std::max(currentH, h)) &&
             ok;
    }
    if (!ok) {
        logWarn("WindowController: minimum size {}x{} failed: {}", w, h,
                SDL_GetError());
    }
    return ok;
}

void WindowController::setUserRect(const Rect& rect) {
    if (!window_) return;
    refreshScreenBounds();
    // A user resize/move can land on another display; resolve the pin's
    // display from the incoming rect before clamping its size against it.
    pc_.setPinnedScreenBounds(userRectScreen_ ? userRectScreen_(rect) : Rect{});
    apply(pc_.setUserRect(rect, SDL_GetTicks()));
}

void WindowController::moveTo(int x, int y) {
    if (!window_) return;
    // A drag moves an already-clamped, settled window; re-querying the display
    // list per motion event would only add latency.
    apply(pc_.setUserOrigin(x, y, SDL_GetTicks()));
}

bool WindowController::toggleZoom() {
    if (!window_) return false;
    refreshScreenBounds();
    if (pc_.zoomed()) {
        apply(pc_.clearZoom(SDL_GetTicks()));
        return false;
    }
    // Fill the display the window lives on, not the pointer's: a popup on a
    // second monitor must zoom there. Falls back to the active screen when
    // the display containing the window cannot be resolved.
    Rect screen = userRectScreen_ ? userRectScreen_(pc_.rect()) : Rect{};
    if (screen.w <= 0 || screen.h <= 0) screen = resolveScreen(screenBounds_);
    apply(pc_.setZoomRect(screen, SDL_GetTicks()));
    return true;
}

int WindowController::contentWidth() const { return pc_.contentWidth(); }

int WindowController::contentHeight() const { return pc_.contentHeight(); }

bool WindowController::toggle(bool contentReady) {
    if (!window_) return false;
    refreshScreenBounds();
    refreshPinnedScreenBounds();
    const Visibility before = pc_.visibility();
    apply(pc_.toggle(SDL_GetTicks(), contentReady));
    // A toggle hides only from Showing/Visible. From Hiding it reverses back to
    // showing, possibly queued behind the prompt wait, and must not be reported
    // as a hide. A style with no hide animation settles straight to Hidden
    // (Crt), so that case counts as a hide too.
    const Visibility after = pc_.visibility();
    const bool wasOn =
        before == Visibility::Showing || before == Visibility::Visible;
    return wasOn &&
           (after == Visibility::Hiding || after == Visibility::Hidden);
}

void WindowController::show() {
    if (!window_) return;
    refreshScreenBounds();
    refreshPinnedScreenBounds();
    apply(pc_.show(SDL_GetTicks()));
}

void WindowController::requestShow(bool contentReady) {
    if (!window_) return;
    refreshScreenBounds();
    refreshPinnedScreenBounds();
    apply(pc_.requestShow(SDL_GetTicks(), contentReady));
}

void WindowController::hide() {
    if (!window_) return;
    refreshScreenBounds();
    apply(pc_.hide(SDL_GetTicks()));
}

void WindowController::cancelPendingShow() { pc_.cancelPendingShow(); }

PresentationFrame WindowController::tick(uint64_t nowMs, bool contentReady) {
    if (!window_) return {};
    // The provider walks the display list, so consult it only when the state
    // machine can use the area: a queued show may start, or an animation may
    // settle. An idle hidden window costs one branch per frame.
    if (pc_.isAnimating() || pc_.isPendingShow()) refreshScreenBounds();
    const PresentationFrame frame = pc_.tick(nowMs, contentReady);
    apply(frame);
    if (frame.hideDue) hideDue_ = true;
    return frame;
}

void WindowController::focusLost(uint64_t nowMs, int delayMs) {
    pc_.focusLost(nowMs, delayMs);
}

void WindowController::focusGained() { pc_.focusGained(); }

bool WindowController::takeHideDue() {
    const bool due = hideDue_;
    hideDue_ = false;
    return due;
}

void WindowController::refreshScreenBounds() {
    const Rect screen = resolveScreen(screenBounds_);
    if (screen.w <= 0 || screen.h <= 0) return;
    apply(pc_.setScreenBounds(screen));
}

void WindowController::refreshPinnedScreenBounds() {
    // Only the calls that may pull a pin back ask for its display: the display
    // list is an AppKit allocation, and an animated frame cannot change it.
    apply(pc_.setPinnedScreenBounds(userRectScreen_ && pc_.hasUserRect()
                                        ? userRectScreen_(pc_.pinnedRect())
                                        : Rect{}));
}

void WindowController::apply(const PresentationFrame& frame) {
    if (!window_) return;

    if (frame.mapped) {
        if (!appliedVisible_) {
            if (!SDL_ShowWindow(window_)) {
                logError("WindowController: SDL_ShowWindow failed: {}",
                         SDL_GetError());
            } else {
                appliedVisible_ = true;
                logDebug("window: mapped at {},{} {}x{} (opacity {:.2f})",
                         frame.rect.x, frame.rect.y, frame.rect.w, frame.rect.h,
                         static_cast<double>(frame.opacity));
            }
        }
        if (frame.apply) {
            // Without native toplevel resize animation, keep the window at
            // its resting rect and let the renderer scale the scene.
            const Rect geometry = pc_.capabilities().windowResize
                                      ? frame.rect
                                      : pc_.targetRect();
            applyGeometry(geometry, frame.opacity);
        }
    } else if (appliedVisible_) {
        if (!SDL_HideWindow(window_)) {
            logWarn("WindowController: SDL_HideWindow failed: {}",
                    SDL_GetError());
        }
        appliedVisible_ = false;
        logDebug("window: unmapped");
    }

    // Edge callbacks live here so every entry point (show, hide, toggle, tick)
    // reports them exactly once. A style whose hide settles inside the call
    // that started it (Crt) needs this as much as an animated one.
    if (frame.becameVisible && onShown) onShown();
    if (frame.becameHidden && onHidden) onHidden();
}

void WindowController::applyGeometry(const Rect& rect, float opacity) {
    if (alwaysOnTopSupported_) {
        const bool onTop =
            (SDL_GetWindowFlags(window_) & SDL_WINDOW_ALWAYS_ON_TOP) != 0;
        if (onTop != pc_.spec().alwaysOnTop) {
            // Platforms that cannot raise a window would fail on every frame;
            // report that once instead of flooding the log.
            if (!alwaysOnTopUnsupported_) {
                if (!SDL_SetWindowAlwaysOnTop(window_, pc_.spec().alwaysOnTop)) {
                    alwaysOnTopUnsupported_ = true;
                    logWarn("WindowController: SDL_SetWindowAlwaysOnTop failed: "
                            "{}",
                            SDL_GetError());
                }
            }
        }
    }

    int w = 0;
    int h = 0;
    if (SDL_GetWindowSize(window_, &w, &h)) {
        if (w != rect.w || h != rect.h) {
            if (!SDL_SetWindowSize(window_, rect.w, rect.h)) {
                logWarn("WindowController: SDL_SetWindowSize failed: {}",
                        SDL_GetError());
            }
        }
    } else {
        logWarn("WindowController: SDL_GetWindowSize failed: {}",
                SDL_GetError());
    }

    int x = 0;
    int y = 0;
    if (pc_.capabilities().windowPosition) {
        if (SDL_GetWindowPosition(window_, &x, &y)) {
            if (x != rect.x || y != rect.y) {
                if (!SDL_SetWindowPosition(window_, rect.x, rect.y)) {
                    logWarn("WindowController: SDL_SetWindowPosition failed: {}",
                            SDL_GetError());
                }
            }
        } else {
            logWarn("WindowController: SDL_GetWindowPosition failed: {}",
                    SDL_GetError());
        }
    }

    const float clamped = std::clamp(opacity, 0.0f, 1.0f);
    const float applied = SDL_GetWindowOpacity(window_);
    // Compositors without per-window alpha fail every frame; stop trying and
    // warn once instead.
    if (!opacityUnsupported_ && std::fabs(applied - clamped) > 0.001f) {
        if (!SDL_SetWindowOpacity(window_, clamped)) {
            opacityUnsupported_ = true;
            logWarn("WindowController: SDL_SetWindowOpacity failed: {}",
                    SDL_GetError());
        }
    }
}

}  // namespace pt
