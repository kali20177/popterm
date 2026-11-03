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

Rect targetFor(const WindowSpec& spec, const Rect& screen, int contentW,
               int contentH) {
    return computeTargetRect(spec.placement, screen, contentW, contentH,
                             spec.marginPx, spec.screenPaddingPx);
}

TransitionEnds hiddenFor(const WindowSpec& spec, const Rect& target,
                         const Rect& screen) {
    return computeHiddenState(spec.placement, target, screen, spec.marginPx,
                              spec.animation.slideFraction);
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
    spec_ = spec;
    state_ = Visibility::Hidden;
    appliedVisible_ = false;

    const Rect screen = resolveScreen(screenBounds_);
    const Rect target = targetFor(spec_, screen, contentW_, contentH_);
    current_ = hiddenFor(spec_, target, screen);
    return true;
}

void WindowController::shutdown() {
    window_ = nullptr;
    screenBounds_ = nullptr;
    onShown = nullptr;
    onHidden = nullptr;
    state_ = Visibility::Hidden;
    current_ = TransitionEnds{};
    appliedVisible_ = false;
}

void WindowController::setSpec(const WindowSpec& spec) {
    spec_ = spec;
    if (!window_) return;

    const Rect screen = resolveScreen(screenBounds_);
    const Rect target = targetFor(spec_, screen, contentW_, contentH_);
    const TransitionEnds hidden = hiddenFor(spec_, target, screen);
    const uint64_t now = SDL_GetTicks();

    switch (state_) {
        case Visibility::Visible:
            current_ = TransitionEnds{target, spec_.opacity};
            applyWindowState();
            break;
        case Visibility::Hidden:
            current_ = hidden;
            break;
        case Visibility::Showing: {
            // Keep the in-flight direction but retarget it from the current
            // interpolated state.
            transition_.update(now);
            const TransitionEnds from{transition_.rect(),
                                     transition_.opacity()};
            current_ = from;
            transition_.begin(from.rect, from.opacity, target, spec_.opacity,
                              now, spec_.animation);
            break;
        }
        case Visibility::Hiding: {
            transition_.update(now);
            const TransitionEnds from{transition_.rect(),
                                     transition_.opacity()};
            current_ = from;
            transition_.begin(from.rect, from.opacity, hidden.rect,
                              hidden.opacity, now, spec_.animation);
            break;
        }
    }
}

const WindowSpec& WindowController::spec() const { return spec_; }

void WindowController::setScreenBoundsProvider(
    std::function<Rect()> provider) {
    screenBounds_ = std::move(provider);
}

void WindowController::setContentSize(int w, int h) {
    contentW_ = std::max(1, w);
    contentH_ = std::max(1, h);
    if (!window_) return;

    const Rect screen = resolveScreen(screenBounds_);
    const Rect target = targetFor(spec_, screen, contentW_, contentH_);
    const TransitionEnds hidden = hiddenFor(spec_, target, screen);
    const uint64_t now = SDL_GetTicks();

    switch (state_) {
        case Visibility::Visible:
            // Resize with no animation: the content changed, the frame must not
            // appear to slide.
            current_ = TransitionEnds{target, spec_.opacity};
            applyWindowState();
            break;
        case Visibility::Hidden:
            current_ = hidden;
            break;
        case Visibility::Showing: {
            transition_.update(now);
            const TransitionEnds from{transition_.rect(),
                                     transition_.opacity()};
            current_ = from;
            transition_.begin(from.rect, from.opacity, target, spec_.opacity,
                              now, spec_.animation);
            break;
        }
        case Visibility::Hiding: {
            transition_.update(now);
            const TransitionEnds from{transition_.rect(),
                                     transition_.opacity()};
            current_ = from;
            transition_.begin(from.rect, from.opacity, hidden.rect,
                              hidden.opacity, now, spec_.animation);
            break;
        }
    }
}

int WindowController::contentWidth() const { return contentW_; }

int WindowController::contentHeight() const { return contentH_; }

void WindowController::toggle() {
    if (state_ == Visibility::Hidden || state_ == Visibility::Hiding) {
        show();
    } else {
        hide();
    }
}

void WindowController::show() {
    if (!window_) return;
    if (state_ == Visibility::Showing || state_ == Visibility::Visible) return;
    startShow(SDL_GetTicks());
}

void WindowController::hide() {
    if (!window_) return;
    if (state_ == Visibility::Hidden || state_ == Visibility::Hiding) return;
    startHide(SDL_GetTicks());
}

void WindowController::startShow(uint64_t nowMs) {
    if (!window_) return;

    const Rect screen = resolveScreen(screenBounds_);
    const Rect target = targetFor(spec_, screen, contentW_, contentH_);
    const TransitionEnds hidden = hiddenFor(spec_, target, screen);

    TransitionEnds from = current_;
    if (state_ == Visibility::Hiding) {
        // Reverse from the exact interpolated state so a quick toggle does not
        // jump. current_ tracks the last tick; ask the Transition once more for
        // the state at this instant.
        transition_.update(nowMs);
        from.rect = transition_.rect();
        from.opacity = transition_.opacity();
    } else if (state_ == Visibility::Hidden) {
        from = hidden;
    }

    state_ = Visibility::Showing;
    current_ = from;
    transition_.begin(from.rect, from.opacity, target, spec_.opacity, nowMs,
                      spec_.animation);
    applyWindowState();
}

void WindowController::startHide(uint64_t nowMs) {
    if (!window_) return;

    const Rect screen = resolveScreen(screenBounds_);
    const Rect target = targetFor(spec_, screen, contentW_, contentH_);
    const TransitionEnds hidden = hiddenFor(spec_, target, screen);

    TransitionEnds from = current_;
    if (state_ == Visibility::Showing) {
        transition_.update(nowMs);
        from.rect = transition_.rect();
        from.opacity = transition_.opacity();
    }

    state_ = Visibility::Hiding;
    current_ = from;
    transition_.begin(from.rect, from.opacity, hidden.rect, hidden.opacity,
                      nowMs, spec_.animation);
}

void WindowController::tick(uint64_t nowMs) {
    // Steady states cost one predictable branch per frame.
    if (state_ != Visibility::Showing && state_ != Visibility::Hiding) return;

    nowMs_ = nowMs;
    transition_.update(nowMs);
    current_.rect = transition_.rect();
    current_.opacity = transition_.opacity();

    if (state_ == Visibility::Showing) {
        if (transition_.running()) {
            applyWindowState();
            return;
        }
        // Settle exactly on the target; rounding can leave a pixel or two.
        const Rect screen = resolveScreen(screenBounds_);
        current_ = TransitionEnds{
            targetFor(spec_, screen, contentW_, contentH_), spec_.opacity};
        state_ = Visibility::Visible;
        applyWindowState();
        if (onShown) onShown();
        return;
    }

    if (transition_.running()) {
        applyWindowState();
        return;
    }

    if (!SDL_HideWindow(window_)) {
        logWarn("WindowController: SDL_HideWindow failed: %s", SDL_GetError());
    }
    appliedVisible_ = false;
    state_ = Visibility::Hidden;

    const Rect screen = resolveScreen(screenBounds_);
    const Rect target = targetFor(spec_, screen, contentW_, contentH_);
    current_ = hiddenFor(spec_, target, screen);
    if (onHidden) onHidden();
}

void WindowController::applyWindowState() {
    if (!window_) return;

    if (!appliedVisible_) {
        if (!SDL_ShowWindow(window_)) {
            logError("WindowController: SDL_ShowWindow failed: %s",
                     SDL_GetError());
        } else {
            appliedVisible_ = true;
        }
    }

    const bool onTop =
        (SDL_GetWindowFlags(window_) & SDL_WINDOW_ALWAYS_ON_TOP) != 0;
    if (onTop != spec_.alwaysOnTop) {
        // Platforms that cannot raise a window would fail on every frame;
        // report that once instead of flooding the log.
        static bool warned = false;
        if (!warned) {
            if (!SDL_SetWindowAlwaysOnTop(window_, spec_.alwaysOnTop)) {
                warned = true;
                logWarn("WindowController: SDL_SetWindowAlwaysOnTop failed: %s",
                        SDL_GetError());
            }
        }
    }

    const Rect target = current_.rect;

    int w = 0;
    int h = 0;
    if (SDL_GetWindowSize(window_, &w, &h)) {
        if (w != target.w || h != target.h) {
            if (!SDL_SetWindowSize(window_, target.w, target.h)) {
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
        if (x != target.x || y != target.y) {
            if (!SDL_SetWindowPosition(window_, target.x, target.y)) {
                logWarn("WindowController: SDL_SetWindowPosition failed: %s",
                        SDL_GetError());
            }
        }
    } else {
        logWarn("WindowController: SDL_GetWindowPosition failed: %s",
                SDL_GetError());
    }

    const float opacity = std::clamp(current_.opacity, 0.0f, 1.0f);
    const float applied = SDL_GetWindowOpacity(window_);
    // Compositors without per-window alpha fail every frame; stop trying and
    // warn once instead.
    static bool opacityUnsupported = false;
    if (!opacityUnsupported && std::fabs(applied - opacity) > 0.001f) {
        if (!SDL_SetWindowOpacity(window_, opacity)) {
            opacityUnsupported = true;
            logWarn("WindowController: SDL_SetWindowOpacity failed: %s",
                    SDL_GetError());
        }
    }
}

}  // namespace pt
