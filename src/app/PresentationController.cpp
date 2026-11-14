#include "app/PresentationController.h"

#include <algorithm>
#include <utility>

namespace pt {

void PresentationController::reset(const WindowSpec& spec) {
    spec_ = spec;
    hasUserRect_ = false;
    userRect_ = Rect{};
    state_ = Visibility::Hidden;
    transition_ = Transition{};
    current_ = hiddenState(targetRect());
    pendingShow_ = false;
    pendingShowDeadlineMs_ = 0;
    hideDeadlineSet_ = false;
    hideDeadlineMs_ = 0;
}

void PresentationController::shutdown() {
    hasUserRect_ = false;
    userRect_ = Rect{};
    state_ = Visibility::Hidden;
    transition_ = Transition{};
    current_ = TransitionEnds{};
    pendingShow_ = false;
    pendingShowDeadlineMs_ = 0;
    hideDeadlineSet_ = false;
    hideDeadlineMs_ = 0;
}

PresentationFrame PresentationController::setSpec(const WindowSpec& spec,
                                                  uint64_t nowMs) {
    // A placement or margin change is a request for a new resting spot, so it
    // wins over a manual rect. A font/padding change arrives through
    // setContentSize instead and keeps the user's position.
    const bool placementMoved =
        spec.placement != spec_.placement || spec.marginPx != spec_.marginPx;
    spec_ = spec;
    if (placementMoved) {
        hasUserRect_ = false;
        userRect_ = Rect{};
    }

    switch (state_) {
        case Visibility::Visible:
            current_ = TransitionEnds{targetRect(), spec_.opacity};
            return frame(true);
        case Visibility::Hidden:
            current_ = hiddenState(targetRect());
            return frame(false);
        case Visibility::Showing: {
            // Keep the in-flight direction but retarget it from the current
            // interpolated state, so a settings change cannot make the window
            // jump.
            retarget(nowMs, TransitionEnds{targetRect(), spec_.opacity});
            return frame(false);
        }
        case Visibility::Hiding: {
            const TransitionEnds hidden = hiddenState(targetRect());
            retarget(nowMs, hidden);
            return frame(false);
        }
    }
    std::unreachable();
}

void PresentationController::setScreenBounds(const Rect& screen) {
    if (screen.w <= 0 || screen.h <= 0) return;
    screen_ = screen;
    if (state_ == Visibility::Hidden) {
        // Nothing is in flight, so the resting rect can follow the new area
        // immediately. A visible window picks the new area up on its next
        // transition.
        current_ = hiddenState(targetRect());
    }
}

PresentationFrame PresentationController::setContentSize(int w, int h,
                                                         uint64_t nowMs) {
    contentW_ = std::max(1, w);
    contentH_ = std::max(1, h);
    if (hasUserRect_) {
        // A pinned window keeps the origin the user dragged it to; only the
        // size follows the grid (font/padding changes, or a live resize).
        userRect_.w = contentW_;
        userRect_.h = contentH_;
    }

    switch (state_) {
        case Visibility::Visible:
            // Resize with no animation: the content changed, the frame must not
            // appear to slide.
            current_ = TransitionEnds{targetRect(), spec_.opacity};
            return frame(true);
        case Visibility::Hidden:
            current_ = hiddenState(targetRect());
            return frame(false);
        case Visibility::Showing: {
            retarget(nowMs, TransitionEnds{targetRect(), spec_.opacity});
            return frame(false);
        }
        case Visibility::Hiding: {
            const TransitionEnds hidden = hiddenState(targetRect());
            retarget(nowMs, hidden);
            return frame(false);
        }
    }
    std::unreachable();
}

PresentationFrame PresentationController::setUserRect(const Rect& rect,
                                                      uint64_t nowMs) {
    hasUserRect_ = true;
    userRect_ = rect;
    // setContentSize updates the pinned size and runs the state switch without
    // losing the origin just stored.
    return setContentSize(std::max(1, rect.w), std::max(1, rect.h), nowMs);
}

PresentationFrame PresentationController::setUserOrigin(int x, int y,
                                                        uint64_t nowMs) {
    if (!hasUserRect_) {
        hasUserRect_ = true;
        userRect_ = Rect{x, y, contentW_, contentH_};
    } else {
        userRect_.x = x;
        userRect_.y = y;
    }
    return setContentSize(contentW_, contentH_, nowMs);
}

PresentationFrame PresentationController::show(uint64_t nowMs) {
    pendingShow_ = false;
    pendingShowDeadlineMs_ = 0;
    // An explicit show wins over a focus-loss auto-hide that is still pending:
    // otherwise opening settings on a visible-but-unfocused window could be
    // hidden by the stale deadline a moment later.
    hideDeadlineSet_ = false;
    hideDeadlineMs_ = 0;
    if (state_ == Visibility::Showing || state_ == Visibility::Visible) {
        // A summon on an already visible window still brings a pinned rect
        // that was dragged off-screen fully back.
        if (state_ == Visibility::Visible && clampUserRectToScreen()) {
            current_ = TransitionEnds{targetRect(), spec_.opacity};
            return frame(true);
        }
        return frame(false);
    }
    startShow(nowMs);
    return frame(true);
}

PresentationFrame PresentationController::requestShow(uint64_t nowMs,
                                                      bool contentReady) {
    if (state_ == Visibility::Showing || state_ == Visibility::Visible) {
        // Already on screen or on the way: a queued show would be a no-op,
        // but the request still disarms a pending focus-loss deadline.
        hideDeadlineSet_ = false;
        hideDeadlineMs_ = 0;
        return frame(false);
    }
    if (contentReady) {
        // show() also clears any pending focus-loss deadline.
        return show(nowMs);
    }
    hideDeadlineSet_ = false;
    hideDeadlineMs_ = 0;

    pendingShow_ = true;
    pendingShowDeadlineMs_ = nowMs + kPromptWaitMs;
    return frame(false);
}

PresentationFrame PresentationController::toggle(uint64_t nowMs,
                                                 bool contentReady) {
    if (pendingShow_) {
        // Second press while waiting: show now instead of toggling twice.
        return show(nowMs);
    }
    if (state_ == Visibility::Hidden || state_ == Visibility::Hiding) {
        return requestShow(nowMs, contentReady);
    }
    return hide(nowMs);
}

PresentationFrame PresentationController::hide(uint64_t nowMs) {
    // An explicit hide also drops a queued prompt-wait show and a pending
    // focus-loss deadline: neither may reopen or re-hide the window after the
    // user dismissed it.
    pendingShow_ = false;
    pendingShowDeadlineMs_ = 0;
    hideDeadlineSet_ = false;
    hideDeadlineMs_ = 0;

    if (state_ == Visibility::Hidden || state_ == Visibility::Hiding) {
        return frame(false);
    }
    startHide(nowMs);
    return frame(false);
}

void PresentationController::cancelPendingShow() {
    pendingShow_ = false;
    pendingShowDeadlineMs_ = 0;
}

PresentationFrame PresentationController::tick(uint64_t nowMs,
                                               bool contentReady) {
    // A queued show starts as soon as the shell produced output or the wait
    // budget is exhausted. Starting it before the animation step means a
    // zero-duration animation settles in this same tick.
    if (pendingShow_ &&
        (contentReady || nowMs >= pendingShowDeadlineMs_)) {
        pendingShow_ = false;
        pendingShowDeadlineMs_ = 0;
        startShow(nowMs);
    }

    bool hideDue = false;
    if (hideDeadlineSet_ && nowMs >= hideDeadlineMs_) {
        // The adapter owns the hide so it can close settings first; the
        // controller only reports the deadline and forgets it.
        hideDeadlineSet_ = false;
        hideDeadlineMs_ = 0;
        hideDue = true;
    }

    PresentationFrame out;
    if (state_ == Visibility::Showing) {
        transition_.update(nowMs);
        current_ = transition_.ends();
        if (!transition_.running()) {
            // Settle exactly on the target; rounding can leave a pixel or two.
            current_ = TransitionEnds{targetRect(), spec_.opacity};
            state_ = Visibility::Visible;
            out.becameVisible = true;
        }
        out.apply = true;
    } else if (state_ == Visibility::Hiding) {
        transition_.update(nowMs);
        current_ = transition_.ends();
        if (!transition_.running()) {
            state_ = Visibility::Hidden;
            current_ = hiddenState(targetRect());
            out.becameHidden = true;
        } else {
            out.apply = true;
        }
    }

    out.rect = current_.rect;
    fillVisual(out);
    out.mapped = state_ != Visibility::Hidden;
    out.hideDue = hideDue;
    return out;
}

void PresentationController::focusLost(uint64_t nowMs, int delayMs) {
    hideDeadlineSet_ = true;
    hideDeadlineMs_ = nowMs + static_cast<uint64_t>(std::max(0, delayMs));
}

void PresentationController::focusGained() {
    hideDeadlineSet_ = false;
    hideDeadlineMs_ = 0;
}

Rect PresentationController::targetRect() const {    if (hasUserRect_) {
        // Keep the user's absolute origin (a moved window must not jump to
        // the pointer's display), but never let it grow past the usable area.
        Rect r = userRect_;
        const int maxW = std::max(1, screen_.w - 2 * spec_.screenPaddingPx);
        const int maxH = std::max(1, screen_.h - 2 * spec_.screenPaddingPx);
        r.w = std::clamp(r.w, 1, maxW);
        r.h = std::clamp(r.h, 1, maxH);
        return r;
    }
    return computeTargetRect(spec_.placement, screen_, contentW_, contentH_,
                             spec_.marginPx, spec_.screenPaddingPx);
}

bool PresentationController::clampUserRectToScreen() {
    if (!hasUserRect_) return false;
    const Rect clamped = clampToScreen(userRect_, screen_, 0);
    if (clamped == userRect_) return false;
    userRect_ = clamped;
    return true;
}

TransitionEnds PresentationController::hiddenState(const Rect& target) const {
    return computeHiddenState(spec_.placement, target, screen_, spec_.marginPx,
                              spec_.animation.slideFraction,
                              spec_.animation.style, spec_.opacity);
}

void PresentationController::fillVisual(PresentationFrame& out) const {
    out.reveal = current_.reveal;
    out.slideX = current_.slideX;
    out.slideY = current_.slideY;
    if (spec_.animation.style == AnimationStyle::Wipe) {
        // The transparent clip does the reveal; the window never fades.
        out.opacity = spec_.opacity;
        out.contentCover = 0.0f;
    } else if (!capabilities_.windowAlpha) {
        // The window cannot fade, so the content is covered by a background
        // layer while the window itself stays at the configured opacity.
        out.opacity = spec_.opacity;
        const float progress =
            spec_.opacity > 0.0f
                ? std::clamp(current_.opacity / spec_.opacity, 0.0f, 1.0f)
                : 1.0f;
        out.contentCover = 1.0f - progress;
    } else {
        out.opacity = current_.opacity;
        out.contentCover = 0.0f;
    }
}

void PresentationController::setCapabilities(
    const PresentationCapabilities& caps) {
    capabilities_ = caps;
}

void PresentationController::retarget(uint64_t nowMs, const TransitionEnds& to) {
    transition_.update(nowMs);
    current_ = transition_.ends();
    transition_.begin(current_, to, nowMs, spec_.animation);
}

void PresentationController::startShow(uint64_t nowMs) {
    clampUserRectToScreen();
    const Rect target = targetRect();
    const TransitionEnds hidden = hiddenState(target);

    TransitionEnds from = current_;
    if (state_ == Visibility::Hiding) {
        // Reverse from the exact interpolated state so a quick toggle does not
        // jump. current_ tracks the last tick; ask the Transition once more for
        // the state at this instant.
        transition_.update(nowMs);
        from = transition_.ends();
    } else if (state_ == Visibility::Hidden) {
        from = hidden;
    }

    state_ = Visibility::Showing;
    current_ = from;
    transition_.begin(from, TransitionEnds{target, spec_.opacity}, nowMs,
                      spec_.animation);
}

void PresentationController::startHide(uint64_t nowMs) {
    const Rect target = targetRect();
    const TransitionEnds hidden = hiddenState(target);

    TransitionEnds from = current_;
    if (state_ == Visibility::Showing) {
        transition_.update(nowMs);
        from = transition_.ends();
    }

    state_ = Visibility::Hiding;
    current_ = from;
    transition_.begin(from, hidden, nowMs, spec_.animation);
}

PresentationFrame PresentationController::frame(bool apply) const {
    PresentationFrame out;
    out.rect = current_.rect;
    fillVisual(out);
    out.mapped = state_ != Visibility::Hidden;
    out.apply = apply;
    return out;
}

}  // namespace pt
