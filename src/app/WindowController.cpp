#include "app/WindowController.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/Log.h"

namespace pt {
namespace {

constexpr Rect kFallbackScreen{0, 0, 1920, 1080};

Rect resolveScreen(const std::function<Rect()>& provider) {
    if (provider) {
        const Rect r = provider();
        if (r.w > 0 && r.h > 0) return r;
    }
    return kFallbackScreen;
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
    return true;
}

void WindowController::shutdown() {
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
    syncScreenBounds();
    apply(pc_.setSpec(spec, SDL_GetTicks()));
}

const WindowSpec& WindowController::spec() const { return pc_.spec(); }

void WindowController::setScreenBoundsProvider(
    std::function<Rect()> provider) {
    screenBounds_ = std::move(provider);
}

void WindowController::setContentSize(int w, int h) {
    syncScreenBounds();
    apply(pc_.setContentSize(std::max(1, w), std::max(1, h),
                             SDL_GetTicks()));
}

int WindowController::contentWidth() const { return pc_.contentWidth(); }

int WindowController::contentHeight() const { return pc_.contentHeight(); }

bool WindowController::toggle(bool contentReady) {
    if (!window_) return false;
    syncScreenBounds();
    const Visibility before = pc_.visibility();
    apply(pc_.toggle(SDL_GetTicks(), contentReady));
    // A toggle hides only from Showing/Visible. From Hiding it reverses back to
    // showing, possibly queued behind the prompt wait, and must not be reported
    // as a hide.
    return before != Visibility::Hiding &&
           pc_.visibility() == Visibility::Hiding;
}

void WindowController::show() {
    if (!window_) return;
    syncScreenBounds();
    apply(pc_.show(SDL_GetTicks()));
}

void WindowController::requestShow(bool contentReady) {
    if (!window_) return;
    syncScreenBounds();
    apply(pc_.requestShow(SDL_GetTicks(), contentReady));
}

void WindowController::hide() {
    if (!window_) return;
    syncScreenBounds();
    apply(pc_.hide(SDL_GetTicks()));
}

void WindowController::cancelPendingShow() { pc_.cancelPendingShow(); }

void WindowController::tick(uint64_t nowMs, bool contentReady) {
    if (!window_) return;
    // The provider walks the display list, so consult it only when the state
    // machine can use the area: a queued show may start, or an animation may
    // settle. An idle hidden window costs one branch per frame.
    if (pc_.isAnimating() || pc_.isPendingShow()) syncScreenBounds();
    const PresentationFrame frame = pc_.tick(nowMs, contentReady);
    apply(frame);
    if (frame.becameVisible && onShown) onShown();
    if (frame.becameHidden && onHidden) onHidden();
    if (frame.hideDue) hideDue_ = true;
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

void WindowController::syncScreenBounds() {
    pc_.setScreenBounds(resolveScreen(screenBounds_));
}

void WindowController::apply(const PresentationFrame& frame) {
    if (!window_) return;

    if (frame.mapped) {
        if (!appliedVisible_) {
            if (!SDL_ShowWindow(window_)) {
                logError("WindowController: SDL_ShowWindow failed: %s",
                         SDL_GetError());
            } else {
                appliedVisible_ = true;
            }
        }
        if (frame.apply) applyGeometry(frame.rect, frame.opacity);
        return;
    }

    if (appliedVisible_) {
        if (!SDL_HideWindow(window_)) {
            logWarn("WindowController: SDL_HideWindow failed: %s",
                    SDL_GetError());
        }
        appliedVisible_ = false;
    }
}

void WindowController::applyGeometry(const Rect& rect, float opacity) {
    const bool onTop =
        (SDL_GetWindowFlags(window_) & SDL_WINDOW_ALWAYS_ON_TOP) != 0;
    if (onTop != pc_.spec().alwaysOnTop) {
        // Platforms that cannot raise a window would fail on every frame;
        // report that once instead of flooding the log.
        if (!alwaysOnTopUnsupported_) {
            if (!SDL_SetWindowAlwaysOnTop(window_, pc_.spec().alwaysOnTop)) {
                alwaysOnTopUnsupported_ = true;
                logWarn("WindowController: SDL_SetWindowAlwaysOnTop failed: %s",
                        SDL_GetError());
            }
        }
    }

    int w = 0;
    int h = 0;
    if (SDL_GetWindowSize(window_, &w, &h)) {
        if (w != rect.w || h != rect.h) {
            if (!SDL_SetWindowSize(window_, rect.w, rect.h)) {
                logWarn("WindowController: SDL_SetWindowSize failed: %s",
                        SDL_GetError());
            }
        }
    } else {
        logWarn("WindowController: SDL_GetWindowSize failed: %s",
                SDL_GetError());
    }

    int x = 0;
    int y = 0;
    if (SDL_GetWindowPosition(window_, &x, &y)) {
        if (x != rect.x || y != rect.y) {
            if (!SDL_SetWindowPosition(window_, rect.x, rect.y)) {
                logWarn("WindowController: SDL_SetWindowPosition failed: %s",
                        SDL_GetError());
            }
        }
    } else {
        logWarn("WindowController: SDL_GetWindowPosition failed: %s",
                SDL_GetError());
    }

    const float clamped = std::clamp(opacity, 0.0f, 1.0f);
    const float applied = SDL_GetWindowOpacity(window_);
    // Compositors without per-window alpha fail every frame; stop trying and
    // warn once instead.
    if (!opacityUnsupported_ && std::fabs(applied - clamped) > 0.001f) {
        if (!SDL_SetWindowOpacity(window_, clamped)) {
            opacityUnsupported_ = true;
            logWarn("WindowController: SDL_SetWindowOpacity failed: %s",
                    SDL_GetError());
        }
    }
}

}  // namespace pt
