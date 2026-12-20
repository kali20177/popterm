#include "app/PresentationController.h"

#include <algorithm>
#include <utility>

#include "render/PaintMath.h"

namespace pt {

Rect windowGeometryForFrame(const PresentationCapabilities& caps,
                            const PresentationFrame& frame,
                            const Rect& target) {
    if (caps.windowResize) return frame.rect;
    if (frame.rect.w == target.w && frame.rect.h == target.h) {
        return Rect{frame.rect.x, frame.rect.y, target.w, target.h};
    }
    return target;
}

bool presentationContentVisible(const PresentationFrame& frame) {
    const float crtCover = frame.crt.active ? frame.crt.cover : 0.0f;
    return sceneContentVisible(frame.opacity, frame.reveal, frame.slideX,
                               frame.slideY, frame.contentCover, crtCover);
}

void PresentationController::reset(const WindowSpec& spec) {
    spec_ = spec;
    hasUserRect_ = false;
    userRect_ = Rect{};
    zoomed_ = false;
    zoomRect_ = Rect{};
    pinnedScreen_ = Rect{};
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
    zoomed_ = false;
    zoomRect_ = Rect{};
    pinnedScreen_ = Rect{};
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

PresentationFrame PresentationController::setScreenBounds(const Rect& screen) {
    if (screen.w <= 0 || screen.h <= 0) return frame(false);
    if (screen == screen_) return frame(false);
    screen_ = screen;
    if (zoomed_) {
        // A zoom fills the display the window currently lives on; if that
        // display changed or vanished, the zoom follows the resolved area
        // instead of keeping the old display's rect.
        zoomRect_ = screen_;
    }
    switch (state_) {
        case Visibility::Hidden:
            current_ = hiddenState(targetRect());
            return frame(false);
        case Visibility::Visible:
            // A visible window cannot keep a frame clamped to the previous
            // display (or zoomed to it): push the new target now.
            current_ = TransitionEnds{targetRect(), spec_.opacity};
            return frame(true);
        case Visibility::Showing:
        case Visibility::Hiding:
            // Keep the in-flight transition's current sample; the target is
            // recomputed from the new bounds on the next state change.
            return frame(false);
    }
    std::unreachable();
}

PresentationFrame PresentationController::setPinnedScreenBounds(
    const Rect& screen) {
    const Rect next = (screen.w > 0 && screen.h > 0) ? screen : Rect{};
    if (next == pinnedScreen_) return frame(false);
    pinnedScreen_ = next;
    switch (state_) {
        case Visibility::Hidden:
            current_ = hiddenState(targetRect());
            return frame(false);
        case Visibility::Visible:
            current_ = TransitionEnds{targetRect(), spec_.opacity};
            return frame(true);
        case Visibility::Showing:
        case Visibility::Hiding:
            return frame(false);
    }
    std::unreachable();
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
    return applyTarget(nowMs);
}

PresentationFrame PresentationController::applyTarget(uint64_t nowMs) {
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
    // An explicit resize ends zoom mode: the new rect is the user's frame,
    // and the next double-click zooms from here.
    zoomed_ = false;
    hasUserRect_ = true;
    userRect_ = rect;
    // setContentSize updates the pinned size and runs the state switch without
    // losing the origin just stored.
    return setContentSize(std::max(1, rect.w), std::max(1, rect.h), nowMs);
}

PresentationFrame PresentationController::setUserOrigin(int x, int y,
                                                        uint64_t nowMs) {
    if (zoomed_) {
        // Dragging a zoomed window moves the full-screen frame; the restore
        // rect stays where the window was before the zoom.
        zoomRect_.x = x;
        zoomRect_.y = y;
        return applyTarget(nowMs);
    }
    if (!hasUserRect_) {
        hasUserRect_ = true;
        userRect_ = Rect{x, y, contentW_, contentH_};
    } else {
        userRect_.x = x;
        userRect_.y = y;
    }
    return setContentSize(contentW_, contentH_, nowMs);
}

PresentationFrame PresentationController::setZoomRect(const Rect& rect,
                                                      uint64_t nowMs) {
    if (rect.w <= 0 || rect.h <= 0) return frame(false);
    if (!zoomed_) {
        // The current frame is where a second double-click returns. If the
        // window was following its placement (no pin yet), keep that frame as
        // the restore pin so the round trip is exact.
        if (!hasUserRect_) {
            hasUserRect_ = true;
            userRect_ = current_.rect;
        }
        zoomed_ = true;
    }
    zoomRect_ = rect;
    return applyTarget(nowMs);
}

PresentationFrame PresentationController::clearZoom(uint64_t nowMs) {
    if (!zoomed_) return frame(false);
    zoomed_ = false;
    // Re-run the state switch against the restore pin (or the placement rest
    // when a settings change dropped it while zoomed).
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
    if (contentReady || spec_.animation.style == AnimationStyle::Crt) {
        // show() also clears any pending focus-loss deadline. Crt opens on the
        // first press: its placeholder picture is what covers the shell's
        // startup, so waiting for output would only delay the show for nothing.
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
    if (spec_.animation.style == AnimationStyle::Crt) {
        // The placeholder picture has no meaningful reverse, so this style has
        // no hide animation: the window is gone in the same call. frame(false)
        // already reports mapped == false; becameHidden is what makes the
        // adapter run its hide bookkeeping without waiting for a tick.
        state_ = Visibility::Hidden;
        transition_ = Transition{};
        current_ = hiddenState(targetRect());
        PresentationFrame out = frame(false);
        out.becameHidden = true;
        return out;
    }
    startHide(nowMs);
    return frame(false);
}

void PresentationController::cancelPendingShow() {
    pendingShow_ = false;
    pendingShowDeadlineMs_ = 0;
}

std::optional<uint64_t> PresentationController::nextDeadlineMs() const {
    std::optional<uint64_t> earliest;
    if (pendingShow_) earliest = pendingShowDeadlineMs_;
    if (hideDeadlineSet_ &&
        (!earliest || hideDeadlineMs_ < *earliest)) {
        earliest = hideDeadlineMs_;
    }
    return earliest;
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
        if (transition_.running() &&
            spec_.animation.style == AnimationStyle::Crt) {
            // The placeholder is a function of the eased progress, not a lerp
            // of the resting endpoints. Its cover and flash stay raw layer
            // alphas: the configured window opacity is applied once to the
            // whole frame (native window alpha or the renderer's final pass),
            // never pre-multiplied into the placeholder.
            out.crt = computeCrtFrame(
                crtSeed_, crtFrame_++,
                easeValue(spec_.animation.ease, transition_.progress()));
        }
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

Rect PresentationController::targetRect() const {
    if (zoomed_) return zoomRect_;
    if (hasUserRect_) {
        // Keep the user's absolute origin (a moved window must not jump to
        // the pointer's display), but never let it grow past the usable area of
        // the display it actually lives on.
        const Rect& screen =
            pinnedScreen_.w > 0 ? pinnedScreen_ : screen_;
        Rect r = userRect_;
        const int maxW = std::max(1, screen.w - 2 * spec_.screenPaddingPx);
        const int maxH = std::max(1, screen.h - 2 * spec_.screenPaddingPx);
        r.w = std::clamp(r.w, 1, maxW);
        r.h = std::clamp(r.h, 1, maxH);
        return r;
    }
    return computeTargetRect(spec_.placement, screen_, contentW_, contentH_,
                             spec_.marginPx, spec_.screenPaddingPx);
}

bool PresentationController::clampUserRectToScreen() {
    if (!hasUserRect_) return false;
    // The pin is an absolute rect and belongs to its own display: using the
    // active (pointer) screen here would drag a popup pinned on a second
    // monitor back to the first one on the next summon.
    const Rect& screen =
        pinnedScreen_.w > 0 ? pinnedScreen_ : screen_;
    const Rect clamped = clampToScreen(userRect_, screen, 0);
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
    } else if (spec_.animation.style == AnimationStyle::Crt) {
        // The placeholder layer carries the whole visual change; the window
        // keeps its configured alpha and never needs a cover fallback.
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

bool PresentationController::fixedWindowScaleAnimation() const {
    if (capabilities_.windowResize) return false;
    if (spec_.animation.style == AnimationStyle::Scale) return true;
    return spec_.animation.style == AnimationStyle::Auto &&
           (spec_.placement == PlacementMode::Center ||
            spec_.placement == PlacementMode::CursorScreen);
}

void PresentationController::retarget(uint64_t nowMs, const TransitionEnds& to) {
    transition_.update(nowMs);
    current_ = transition_.ends();
    if (spec_.animation.style == AnimationStyle::Crt &&
        state_ == Visibility::Showing) {
        // Crt is driven by the eased progress, not by the resting endpoints:
        // restarting the transition would snap the placeholder back to its
        // 2-pixel scanline. Keep the running clock; the settle path already
        // lands on the fresh target rect and opacity.
        return;
    }
    transition_.begin(current_, to, nowMs, spec_.animation,
                      state_ == Visibility::Showing &&
                          fixedWindowScaleAnimation());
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
    // One tear pattern per summon: the seed comes from the clock so every
    // summon looks different, but a whole animation is reproducible from it.
    crtSeed_ = static_cast<uint32_t>(nowMs * 2654435761ull) | 1u;
    crtFrame_ = 0;
    transition_.begin(from, TransitionEnds{target, spec_.opacity}, nowMs,
                      spec_.animation, fixedWindowScaleAnimation());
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
