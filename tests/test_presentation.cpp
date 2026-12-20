// PresentationController: clock-injected visibility state machine. No SDL.
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "app/AttentionPolicy.h"
#include "app/PresentationController.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,   \
                         __LINE__, #cond);                                \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

bool near(float a, float b) { return std::fabs(a - b) < 1e-6f; }

constexpr Rect kScreen{0, 0, 1920, 1080};

// Drop-down placement with a linear 100 ms animation keeps every expected
// intermediate frame easy to state exactly.
WindowSpec makeSpec() {
    WindowSpec spec;
    spec.placement = PlacementMode::DropDownTop;
    spec.marginPx = 8;
    spec.screenPaddingPx = 16;
    spec.opacity = 1.0f;
    spec.animation.enabled = true;
    spec.animation.durationMs = 100;
    spec.animation.ease = Ease::Linear;
    spec.animation.slideFraction = 1.0f;
    return spec;
}

// 960x480 content: target (480, 8), hidden (480, -488).
constexpr Rect kTarget{480, 8, 960, 480};
constexpr Rect kHidden{480, -488, 960, 480};
// 1200x600 content: target (360, 8), hidden (360, -608).
constexpr Rect kTarget1200{360, 8, 1200, 600};
constexpr Rect kHidden1200{360, -608, 1200, 600};

PresentationController fresh(const WindowSpec& spec = makeSpec()) {
    PresentationController pc;
    pc.setScreenBounds(kScreen);
    pc.setContentSize(960, 480, 0);
    pc.reset(spec);
    return pc;
}

WindowSpec makeStyledSpec(AnimationStyle style, PlacementMode placement) {
    WindowSpec spec = makeSpec();
    spec.animation.style = style;
    spec.placement = placement;
    return spec;
}

void testToggleReversesMidShow() {
    PresentationController pc = fresh();

    PresentationFrame f = pc.requestShow(1000, true);
    CHECK(pc.visibility() == Visibility::Showing);
    CHECK(pc.isAnimating());
    CHECK(f.mapped);
    CHECK(f.apply);
    CHECK(f.rect == kHidden);
    CHECK(near(f.opacity, 0.0f));

    f = pc.tick(1050, true);
    CHECK(f.apply);
    CHECK(f.rect.y == -240);  // halfway from -488 to 8
    CHECK(near(f.opacity, 0.5f));

    // Toggle mid-show: the hide restarts from the exact interpolated frame, so
    // there is no position or opacity jump.
    const Rect before = f.rect;
    const float opacityBefore = f.opacity;
    f = pc.toggle(1050, true);
    CHECK(pc.visibility() == Visibility::Hiding);
    CHECK(f.rect == before);
    CHECK(near(f.opacity, opacityBefore));
    CHECK(!f.apply);  // nothing changes at the instant of the reversal

    f = pc.tick(1075, true);
    CHECK(f.rect.y == -302);
    CHECK(near(f.opacity, 0.375f));

    f = pc.tick(1100, true);
    CHECK(f.rect.y == -364);
    CHECK(near(f.opacity, 0.25f));

    f = pc.tick(1150, true);
    CHECK(f.becameHidden);
    CHECK(!f.mapped);
    CHECK(!f.apply);
    CHECK(f.rect == kHidden);
    CHECK(near(f.opacity, 0.0f));
    CHECK(pc.visibility() == Visibility::Hidden);
}

void testToggleReversesMidHide() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    PresentationFrame f = pc.tick(100, true);
    CHECK(f.becameVisible);
    CHECK(pc.isVisible());
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 1.0f));

    f = pc.hide(200);
    CHECK(pc.visibility() == Visibility::Hiding);
    CHECK(f.rect == kTarget);

    f = pc.tick(250, true);
    CHECK(f.rect.y == -240);
    CHECK(near(f.opacity, 0.5f));

    // Toggle mid-hide: reverses back to the target with no jump.
    const Rect before = f.rect;
    const float opacityBefore = f.opacity;
    f = pc.toggle(250, true);
    CHECK(pc.visibility() == Visibility::Showing);
    CHECK(f.rect == before);
    CHECK(near(f.opacity, opacityBefore));

    f = pc.tick(300, true);
    CHECK(f.rect.y == -116);
    CHECK(near(f.opacity, 0.75f));

    f = pc.tick(350, true);
    CHECK(f.becameVisible);
    CHECK(pc.isVisible());
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 1.0f));
}

void testShowWaitsForPromptOutput() {
    PresentationController pc = fresh();

    PresentationFrame f = pc.requestShow(1000, false);
    CHECK(pc.visibility() == Visibility::Hidden);
    CHECK(pc.isPendingShow());
    CHECK(!f.mapped);
    CHECK(!f.apply);

    // Before the 1200 ms budget expires the popup stays hidden and empty.
    f = pc.tick(2199, false);
    CHECK(pc.visibility() == Visibility::Hidden);
    CHECK(pc.isPendingShow());
    CHECK(!f.mapped);

    // The deadline opens it even without output, so a silent command cannot
    // keep the popup invisible forever.
    f = pc.tick(2200, false);
    CHECK(pc.visibility() == Visibility::Showing);
    CHECK(!pc.isPendingShow());
    CHECK(f.mapped);

    // First output before the deadline starts the show immediately.
    PresentationController early = fresh();
    early.requestShow(1000, false);
    CHECK(early.isPendingShow());
    f = early.tick(1300, true);
    CHECK(f.mapped);
    CHECK(early.visibility() == Visibility::Showing);
    CHECK(!early.isPendingShow());
}

void testSecondToggleWhileWaitingShowsNow() {
    PresentationController pc = fresh();
    pc.requestShow(1000, false);
    CHECK(pc.isPendingShow());

    // Second press: show now instead of toggling twice.
    PresentationFrame f = pc.toggle(1100, false);
    CHECK(!pc.isPendingShow());
    CHECK(pc.visibility() == Visibility::Showing);
    CHECK(f.mapped);

    f = pc.tick(1200, false);
    CHECK(f.becameVisible);
    CHECK(pc.isVisible());
}

void testHideCancelsQueuedShow() {
    PresentationController pc = fresh();
    pc.requestShow(1000, false);
    CHECK(pc.isPendingShow());

    pc.hide(1100);
    CHECK(!pc.isPendingShow());

    // The old deadline must not reopen the popup.
    const PresentationFrame f = pc.tick(5000, false);
    CHECK(pc.visibility() == Visibility::Hidden);
    CHECK(!f.mapped);
}

void testFocusLossHideDelay() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    CHECK(pc.isVisible());

    pc.focusLost(1000, 250);
    PresentationFrame f = pc.tick(1249, true);
    CHECK(!f.hideDue);
    CHECK(pc.isVisible());

    // The deadline only reports the hide; the adapter closes settings first.
    f = pc.tick(1250, true);
    CHECK(f.hideDue);
    CHECK(pc.isVisible());

    // The deadline fires exactly once.
    f = pc.tick(1300, true);
    CHECK(!f.hideDue);

    // Adapter flow: consume hideDue, close settings, then hide.
    f = pc.hide(1300);
    CHECK(f.mapped);
    CHECK(pc.visibility() == Visibility::Hiding);
    f = pc.tick(1400, true);
    CHECK(f.becameHidden);
    CHECK(pc.visibility() == Visibility::Hidden);
}

void testFocusGainedCancelsHideDelay() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);

    pc.focusLost(1000, 250);
    pc.focusGained();

    const PresentationFrame f = pc.tick(5000, true);
    CHECK(!f.hideDue);
    CHECK(pc.isVisible());
}

// An explicit show (the settings panel calls it on an already visible window)
// and an explicit requestShow both disarm a pending focus-loss auto-hide.
void testExplicitShowCancelsHideDelay() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    CHECK(pc.isVisible());

    pc.focusLost(1000, 250);
    PresentationFrame f = pc.show(1100);
    CHECK(pc.isVisible());
    CHECK(!f.apply);  // already settled: no geometry change
    f = pc.tick(5000, true);
    CHECK(!f.hideDue);
    CHECK(pc.isVisible());

    // A no-op requestShow while visible must clear the deadline as well.
    pc.focusLost(6000, 250);
    f = pc.requestShow(6100, false);
    CHECK(!f.apply);
    CHECK(!pc.isPendingShow());
    f = pc.tick(9000, true);
    CHECK(!f.hideDue);
    CHECK(pc.isVisible());
}

void testContentSizeRetargetsDuringShow() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    PresentationFrame f = pc.tick(50, true);
    CHECK(f.rect.y == -240);

    const Rect before = f.rect;
    const float opacityBefore = f.opacity;
    f = pc.setContentSize(1200, 600, 50);
    CHECK(!f.apply);  // retarget only; the next tick applies the new frame
    CHECK(f.rect == before);
    CHECK(near(f.opacity, opacityBefore));
    CHECK(pc.visibility() == Visibility::Showing);

    f = pc.tick(150, true);
    CHECK(f.becameVisible);
    CHECK(f.rect == kTarget1200);
    CHECK(near(f.opacity, 1.0f));
    CHECK(pc.isVisible());
}

void testContentSizeRetargetsDuringHide() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    pc.hide(200);
    PresentationFrame f = pc.tick(250, true);
    CHECK(f.rect.y == -240);

    const Rect before = f.rect;
    f = pc.setContentSize(1200, 600, 250);
    CHECK(!f.apply);
    CHECK(f.rect == before);
    CHECK(pc.visibility() == Visibility::Hiding);

    f = pc.tick(350, true);
    CHECK(f.becameHidden);
    CHECK(f.rect == kHidden1200);
    CHECK(near(f.opacity, 0.0f));
    CHECK(pc.visibility() == Visibility::Hidden);
}

void testSetSpecRetargetsDuringShow() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    PresentationFrame f = pc.tick(50, true);
    CHECK(f.rect.y == -240);
    CHECK(near(f.opacity, 0.5f));

    WindowSpec next = makeSpec();
    next.opacity = 0.4f;
    f = pc.setSpec(next, 50);
    CHECK(!f.apply);
    CHECK(f.rect.y == -240);
    CHECK(near(f.opacity, 0.5f));

    // The retargeted transition still ends on the new target opacity.
    f = pc.tick(150, true);
    CHECK(f.becameVisible);
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 0.4f));
}

void testResizeSnapsWhileVisible() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    CHECK(pc.isVisible());

    // A visible window resizes in place: no slide, no animation.
    PresentationFrame f = pc.setContentSize(1200, 600, 500);
    CHECK(f.apply);
    CHECK(f.mapped);
    CHECK(f.rect == kTarget1200);
    CHECK(near(f.opacity, 1.0f));
    CHECK(pc.isVisible());

    f = pc.tick(516, true);
    CHECK(!f.apply);
    CHECK(!f.becameVisible);
    CHECK(f.rect == kTarget1200);
}

void testSpecSnapsWhileVisible() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    CHECK(pc.isVisible());

    WindowSpec next = makeSpec();
    next.opacity = 0.6f;
    const PresentationFrame f = pc.setSpec(next, 500);
    CHECK(f.apply);
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 0.6f));
    CHECK(pc.isVisible());
}

// A user resize pins the window: the placement-derived rest is replaced for
// the rest of the session, and the origin survives later content changes.
void testUserRectPinsVisibleWindow() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    CHECK(pc.isVisible());

    PresentationFrame f = pc.setUserRect(Rect{100, 200, 500, 300}, 500);
    CHECK(f.apply);
    CHECK(f.mapped);
    CHECK(f.rect == (Rect{100, 200, 500, 300}));
    CHECK(pc.hasUserRect());
    CHECK(pc.contentWidth() == 500);
    CHECK(pc.contentHeight() == 300);

    // Font/padding changes re-snap the size but keep the origin.
    f = pc.setContentSize(600, 400, 520);
    CHECK(f.apply);
    CHECK(f.rect == (Rect{100, 200, 600, 400}));

    // A move updates only the origin.
    f = pc.setUserOrigin(50, 60, 540);
    CHECK(f.apply);
    CHECK(f.rect == (Rect{50, 60, 600, 400}));
}

// The pinned rect is the resting rect: hide slides away from it and the next
// show returns to it, not to the placement-derived target.
void testUserRectSurvivesHideShow() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    pc.setUserRect(Rect{100, 200, 500, 300}, 200);

    pc.hide(300);
    PresentationFrame f = pc.tick(400, true);
    // DropDownTop slides one window height plus margin above the screen; the
    // pinned x is kept.
    CHECK(f.becameHidden);
    CHECK(f.rect == (Rect{100, -308, 500, 300}));

    pc.requestShow(1000, true);
    f = pc.tick(1100, true);
    CHECK(f.becameVisible);
    CHECK(f.rect == (Rect{100, 200, 500, 300}));
}

// Placement and margin are the placement's own knobs: changing either clears
// the pin so the setting visibly takes effect.
void testPlacementChangeClearsUserRect() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    pc.setUserRect(Rect{100, 200, 500, 300}, 200);

    WindowSpec next = makeSpec();
    next.placement = PlacementMode::Center;
    PresentationFrame f = pc.setSpec(next, 300);
    CHECK(f.apply);
    CHECK(!pc.hasUserRect());
    CHECK(f.rect == (Rect{710, 260, 500, 300}));
}

void testMarginChangeClearsUserRect() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    pc.setUserRect(Rect{100, 200, 500, 300}, 200);

    WindowSpec next = makeSpec();
    next.marginPx = 40;
    const PresentationFrame f = pc.setSpec(next, 300);
    CHECK(f.apply);
    CHECK(!pc.hasUserRect());
    CHECK(f.rect == (Rect{710, 40, 500, 300}));
}

// Updating an unrelated spec field keeps the user's rect.
void testSameSpecKeepsUserRect() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    pc.setUserRect(Rect{100, 200, 500, 300}, 200);

    WindowSpec next = makeSpec();
    next.opacity = 0.6f;
    const PresentationFrame f = pc.setSpec(next, 300);
    CHECK(f.apply);
    CHECK(pc.hasUserRect());
    CHECK(f.rect == (Rect{100, 200, 500, 300}));
}

// The size never outgrows the usable screen, but the origin stays absolute:
// a window moved to another display must not jump to the pointer's screen.
void testUserRectClampsSizeNotOrigin() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);

    const PresentationFrame f =
        pc.setUserRect(Rect{1800, 900, 3000, 3000}, 200);
    CHECK(f.apply);
    CHECK(f.rect == (Rect{1800, 900, 1888, 1048}));
}

// A pin installed while hidden becomes the show target.
void testUserRectWhileHidden() {
    PresentationController pc = fresh();
    PresentationFrame f = pc.setUserRect(Rect{100, 200, 500, 300}, 0);
    CHECK(!f.apply);
    CHECK(!f.mapped);
    CHECK(pc.hasUserRect());
    CHECK(pc.rect() == (Rect{100, -308, 500, 300}));

    f = pc.requestShow(0, true);
    CHECK(f.mapped);
    f = pc.tick(100, true);
    CHECK(f.becameVisible);
    CHECK(f.rect == (Rect{100, 200, 500, 300}));
}

// A new window starts from placement again; the pin is per-session state.
void testResetClearsUserRect() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    pc.setUserRect(Rect{100, 200, 500, 300}, 200);
    CHECK(pc.hasUserRect());

    pc.reset(makeSpec());
    CHECK(!pc.hasUserRect());
    CHECK(pc.visibility() == Visibility::Hidden);
    // The placement rest is derived again from the kept content size (500x300)
    // and the drop-down margin, not from the pinned origin.
    CHECK(pc.rect() == (Rect{710, -308, 500, 300}));
}

// Double-click zoom: the target is the usable screen area, not fullscreen.
// A second double-click restores the frame from before the zoom; that frame
// becomes a pin so a later hide/show returns to it.
void testZoomFillsScreenAndRestores() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    CHECK(pc.isVisible());

    PresentationFrame f = pc.setZoomRect(kScreen, 200);
    CHECK(f.apply);
    CHECK(f.rect == kScreen);
    CHECK(pc.zoomed());
    // Zoom is geometry, not a content change.
    CHECK(pc.contentWidth() == 960);
    CHECK(pc.contentHeight() == 480);

    f = pc.clearZoom(300);
    CHECK(f.apply);
    CHECK(!pc.zoomed());
    CHECK(f.rect == kTarget);
    CHECK(pc.hasUserRect());
}

void testZoomSurvivesHideShow() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    pc.setZoomRect(kScreen, 200);

    pc.hide(300);
    PresentationFrame f = pc.tick(400, true);
    CHECK(f.becameHidden);
    CHECK(f.rect.w == kScreen.w);
    CHECK(f.rect.h == kScreen.h);
    CHECK(f.rect.y < 0);  // drop-down hide slides above the screen

    pc.requestShow(1000, true);
    f = pc.tick(1100, true);
    CHECK(f.becameVisible);
    CHECK(f.rect == kScreen);
    CHECK(pc.zoomed());

    f = pc.clearZoom(1200);
    CHECK(f.rect == kTarget);
}

// Moving a zoomed window keeps the full-screen size; the restore frame is
// the user rect from before the zoom.
void testMoveWhileZoomedKeepsZoomFrame() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    pc.setUserRect(Rect{100, 200, 500, 300}, 200);
    pc.setZoomRect(kScreen, 300);

    PresentationFrame f = pc.setUserOrigin(50, 60, 320);
    CHECK(pc.zoomed());
    CHECK(f.rect == (Rect{50, 60, kScreen.w, kScreen.h}));

    f = pc.clearZoom(400);
    CHECK(!pc.zoomed());
    CHECK(f.rect == (Rect{100, 200, 500, 300}));
}

// Changing the display usable bounds retargets a visible window even when its
// scale did not change, and a zoomed window follows the newly resolved display
// instead of staying on the removed one. Repeating the same bounds must not
// reset a zoomed window that was moved within its display.
void testScreenBoundsChangeRetargetsVisibleAndZoom() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    CHECK(pc.isVisible());
    CHECK(pc.rect() == kTarget);

    constexpr Rect kSecondDisplay{1920, 0, 1280, 720};
    PresentationFrame f = pc.setScreenBounds(kSecondDisplay);
    CHECK(f.apply);
    CHECK(f.rect == (Rect{2080, 8, 960, 480}));
    CHECK(pc.rect() == (Rect{2080, 8, 960, 480}));

    // Zoom fills the new display, not the old one.
    pc.setZoomRect(kSecondDisplay, 200);
    CHECK(pc.zoomed());
    constexpr Rect kThirdDisplay{0, 0, 1440, 900};
    f = pc.setScreenBounds(kThirdDisplay);
    CHECK(f.apply);
    CHECK(pc.zoomed());
    CHECK(f.rect == kThirdDisplay);
    CHECK(pc.rect() == kThirdDisplay);

    // A zoomed window moved within its display keeps its origin when the
    // same bounds are pushed again.
    f = pc.setUserOrigin(50, 60, 300);
    CHECK(f.rect == (Rect{50, 60, kThirdDisplay.w, kThirdDisplay.h}));
    f = pc.setScreenBounds(kThirdDisplay);
    CHECK(!f.apply);
    CHECK(pc.rect() == (Rect{50, 60, kThirdDisplay.w, kThirdDisplay.h}));
}

// A pinned visible window clamps its size against the pin's own display; when
// that display resolves smaller (or is replaced), the new bounds take effect.
void testPinnedBoundsChangeUpdatesVisibleClamp() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    pc.setUserRect(Rect{100, 200, 1700, 800}, 150);
    CHECK(pc.rect() == (Rect{100, 200, 1700, 800}));

    // 1280x720 usable with 16 px padding => 1248x688 max.
    PresentationFrame f =
        pc.setPinnedScreenBounds(Rect{1920, 0, 1280, 720});
    CHECK(f.apply);
    CHECK(f.rect == (Rect{100, 200, 1248, 688}));
    CHECK(pc.rect() == (Rect{100, 200, 1248, 688}));
}

// An explicit resize (edge drag) leaves zoom mode and becomes the new user
// rect; clearZoom() then has nothing to restore.
void testResizeLeavesZoomMode() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    pc.setZoomRect(kScreen, 200);

    PresentationFrame f = pc.setUserRect(Rect{10, 20, 800, 600}, 300);
    CHECK(!pc.zoomed());
    CHECK(f.rect == (Rect{10, 20, 800, 600}));

    f = pc.clearZoom(400);
    CHECK(!pc.zoomed());
    CHECK(f.rect == (Rect{10, 20, 800, 600}));
}

void testDisabledAnimationSettlesImmediately() {
    WindowSpec spec = makeSpec();
    spec.animation.enabled = false;
    PresentationController pc = fresh(spec);
    PresentationFrame f = pc.requestShow(1000, true);
    CHECK(f.mapped);
    CHECK(f.apply);
    CHECK(pc.visibility() == Visibility::Showing);
    CHECK(f.rect == kHidden);

    f = pc.tick(1000, true);
    CHECK(f.becameVisible);
    CHECK(pc.isVisible());
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 1.0f));

    f = pc.hide(1000);
    CHECK(pc.visibility() == Visibility::Hiding);
    f = pc.tick(1000, true);
    CHECK(f.becameHidden);
    CHECK(!f.mapped);
    CHECK(pc.visibility() == Visibility::Hidden);
    CHECK(f.rect == kHidden);
}

void testZeroDurationSettlesImmediately() {
    WindowSpec spec = makeSpec();
    spec.animation.durationMs = 0;  // enabled, but no frames to interpolate

    PresentationController pc = fresh(spec);
    pc.requestShow(1000, true);
    PresentationFrame f = pc.tick(1000, true);
    CHECK(f.becameVisible);
    CHECK(pc.isVisible());
    CHECK(f.rect == kTarget);

    pc.hide(1000);
    f = pc.tick(1000, true);
    CHECK(f.becameHidden);
    CHECK(pc.visibility() == Visibility::Hidden);
}

// Fade keeps the target rect from the first frame and only moves alpha.
void testFadeStyleKeepsTargetRect() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Fade,
                             PlacementMode::DropDownTop));

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(f.mapped);
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 0.0f));
    CHECK(near(f.reveal, 1.0f));

    f = pc.tick(50, true);
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 0.5f));
    CHECK(near(f.reveal, 1.0f));

    f = pc.tick(100, true);
    CHECK(f.becameVisible);
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 1.0f));
    CHECK(near(f.reveal, 1.0f));
}

// Scale shrinks around the target centre even when placement is directional.
void testScaleStyleShrinksAroundTarget() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Scale,
                             PlacementMode::DropDownTop));

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(f.mapped);
    CHECK(f.rect == (Rect{528, 32, 864, 432}));
    CHECK(near(f.opacity, 0.0f));

    f = pc.tick(100, true);
    CHECK(f.becameVisible);
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 1.0f));
}

// Auto keeps the historical centre scale-in, so old configs look the same.
void testAutoCenterStillScales() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Auto, PlacementMode::Center));

    const PresentationFrame f = pc.requestShow(0, true);
    CHECK(f.mapped);
    CHECK(f.rect == (Rect{499, 209, 922, 462}));
    CHECK(near(f.opacity, 0.0f));
}

// A fixed-size window renders the scale inside itself, so an OutBack overshoot
// past the target rect cannot be drawn. The monotonic part of the curve is
// stretched over the full duration: the animation keeps moving until the end
// and never leaves the target bounds.
void testFixedWindowScaleOutBackStaysInTarget() {
    for (const AnimationStyle style :
         {AnimationStyle::Scale, AnimationStyle::Auto}) {
        WindowSpec spec = makeStyledSpec(style, PlacementMode::Center);
        spec.animation.ease = Ease::OutBack;
        spec.animation.durationMs = 100;

        PresentationController pc = fresh(spec);
        PresentationCapabilities caps;
        caps.windowResize = false;
        pc.setCapabilities(caps);
        pc.requestShow(0, true);

        int lastW = 0;
        int midW = 0;
        for (uint64_t t = 0; t <= 100; t += 10) {
            const PresentationFrame f = pc.tick(t, true);
            CHECK(f.rect.w <= 960);
            CHECK(f.rect.h <= 480);
            CHECK(f.rect.w >= lastW);
            if (t < 100) CHECK(f.rect.w < 960);
            if (t == 50) midW = f.rect.w;
            lastW = f.rect.w;
        }
        CHECK(lastW == 960);
        CHECK(midW > 0 && midW < 960);

        // The last stretch is still visibly moving, not held flat at target.
        PresentationController late = fresh(spec);
        late.setCapabilities(caps);
        late.requestShow(0, true);
        const PresentationFrame almost = late.tick(90, true);
        CHECK(almost.rect.w > midW);
        CHECK(almost.rect.w < 960);
    }
}

// Fixed-window platforms keep the toplevel at its target size. A scaled frame
// also keeps the target origin because the renderer centres the scene inside
// it; an auto edge-placement frame has the target size and moves the window by
// its interpolated origin.
void testWindowGeometryForFrame() {
    const Rect target{480, 200, 960, 480};
    PresentationCapabilities resizing;
    resizing.windowResize = true;
    PresentationCapabilities fixed;
    fixed.windowResize = false;

    PresentationFrame scaled;
    scaled.rect = Rect{499, 209, 922, 462};
    CHECK(windowGeometryForFrame(resizing, scaled, target) == scaled.rect);
    CHECK(windowGeometryForFrame(fixed, scaled, target) == target);

    PresentationFrame edge;
    edge.rect = Rect{480, -488, 960, 480};
    CHECK(windowGeometryForFrame(resizing, edge, target) == edge.rect);
    CHECK(windowGeometryForFrame(fixed, edge, target) == edge.rect);

    PresentationFrame resting;
    resting.rect = target;
    CHECK(windowGeometryForFrame(fixed, resting, target) == target);
}

// Platforms that resize the toplevel keep the historical OutBack bounce past
// the target rect.
void testWindowResizeScaleOutBackStillOvershoots() {
    WindowSpec spec =
        makeStyledSpec(AnimationStyle::Scale, PlacementMode::Center);
    spec.animation.ease = Ease::OutBack;
    spec.animation.durationMs = 100;
    PresentationController pc = fresh(spec);
    pc.requestShow(0, true);

    int maxW = 0;
    for (uint64_t t = 0; t <= 100; t += 5) {
        const PresentationFrame f = pc.tick(t, true);
        if (f.rect.w > maxW) maxW = f.rect.w;
    }
    CHECK(maxW > 960);
}

// Slide is a renderer-level content move: the window rect stays at the target
// and the scene comes in from the placement's edge.
void testSlideStyleSlidesContentFromTop() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Slide, PlacementMode::Center));

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(f.rect == (Rect{480, 200, 960, 480}));
    CHECK(near(f.slideY, -1.0f));
    CHECK(near(f.slideX, 0.0f));
    CHECK(near(f.opacity, 0.0f));

    f = pc.tick(50, true);
    CHECK(f.rect == (Rect{480, 200, 960, 480}));
    CHECK(near(f.slideY, -0.5f));
    CHECK(near(f.opacity, 0.5f));

    f = pc.tick(100, true);
    CHECK(f.becameVisible);
    CHECK(f.rect == (Rect{480, 200, 960, 480}));
    CHECK(near(f.slideY, 0.0f));
}

// Wipe keeps geometry and alpha at rest; the transparent clip reveals.
void testWipeStyleRevealsInPlace() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Wipe,
                             PlacementMode::DropDownTop));

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(f.mapped);
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 1.0f));
    CHECK(near(f.reveal, 0.0f));

    f = pc.tick(50, true);
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 1.0f));
    CHECK(near(f.reveal, 0.5f));

    f = pc.tick(100, true);
    CHECK(f.becameVisible);
    CHECK(near(f.opacity, 1.0f));
    CHECK(near(f.reveal, 1.0f));
}

// Hide plays the wipe backwards and settles fully clipped.
void testWipeStyleHidesInReverse() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Wipe,
                             PlacementMode::DropDownTop));
    pc.requestShow(0, true);
    pc.tick(100, true);
    CHECK(pc.isVisible());

    PresentationFrame f = pc.hide(200);
    CHECK(f.mapped);
    f = pc.tick(250, true);
    CHECK(near(f.reveal, 0.5f));
    CHECK(near(f.opacity, 1.0f));
    CHECK(f.rect == kTarget);

    f = pc.tick(300, true);
    CHECK(f.becameHidden);
    CHECK(near(f.reveal, 0.0f));
    CHECK(!f.mapped);
}

// Slide no longer depends on window positioning: the content offset is the
// same on every platform, and only the fade falls back without window alpha.
void testSlideIgnoresPositionCapability() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Slide,
                             PlacementMode::DropDownTop));
    pc.setCapabilities(PresentationCapabilities{true, false});

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(f.rect == kTarget);
    CHECK(near(f.slideY, -1.0f));
    CHECK(near(f.opacity, 0.0f));

    f = pc.tick(50, true);
    CHECK(near(f.slideY, -0.5f));
    CHECK(near(f.opacity, 0.5f));

    f = pc.tick(100, true);
    CHECK(f.becameVisible);
    CHECK(near(f.slideY, 0.0f));
}

void testSlideWithoutWindowAlphaKeepsOffsets() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Slide,
                             PlacementMode::DropDownTop));
    pc.setCapabilities(PresentationCapabilities{false, false});

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(near(f.opacity, 1.0f));
    CHECK(near(f.contentCover, 1.0f));
    CHECK(near(f.slideY, -1.0f));

    f = pc.tick(50, true);
    CHECK(near(f.contentCover, 0.5f));
    CHECK(near(f.slideY, -0.5f));
}

// Without per-window alpha the fade moves to a content cover and the window
// stays at its configured opacity.
void testFadeWithoutWindowAlphaUsesContentCover() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Fade,
                             PlacementMode::DropDownTop));
    pc.setCapabilities(PresentationCapabilities{false, false});

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(f.mapped);
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 1.0f));
    CHECK(near(f.contentCover, 1.0f));

    f = pc.tick(50, true);
    CHECK(near(f.opacity, 1.0f));
    CHECK(near(f.contentCover, 0.5f));

    f = pc.tick(100, true);
    CHECK(f.becameVisible);
    CHECK(near(f.contentCover, 0.0f));
    CHECK(near(f.opacity, 1.0f));

    f = pc.hide(200);
    CHECK(f.mapped);
    f = pc.tick(250, true);
    CHECK(near(f.contentCover, 0.5f));
    f = pc.tick(300, true);
    CHECK(f.becameHidden);
    CHECK(near(f.contentCover, 1.0f));
}

// A configured window opacity below 1 must not leave a permanent cover.
void testContentCoverRespectsConfiguredOpacity() {
    WindowSpec spec = makeStyledSpec(AnimationStyle::Fade,
                                     PlacementMode::DropDownTop);
    spec.opacity = 0.4f;
    PresentationController pc = fresh(spec);
    pc.setCapabilities(PresentationCapabilities{false, true});

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(near(f.contentCover, 1.0f));
    CHECK(near(f.opacity, 0.4f));

    f = pc.tick(50, true);
    // Halfway through the alpha ramp: 0.2 of 0.4 -> half a cover.
    CHECK(near(f.contentCover, 0.5f));

    f = pc.tick(100, true);
    CHECK(near(f.contentCover, 0.0f));
    CHECK(near(f.opacity, 0.4f));
}

// Scale keeps its geometry when alpha is unavailable; only the fade moves.
void testScaleWithoutWindowAlphaKeepsGeometry() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Scale,
                             PlacementMode::DropDownTop));
    pc.setCapabilities(PresentationCapabilities{false, true});

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(f.rect == (Rect{528, 32, 864, 432}));
    CHECK(near(f.opacity, 1.0f));
    CHECK(near(f.contentCover, 1.0f));

    f = pc.tick(50, true);
    CHECK(near(f.contentCover, 0.5f));

    f = pc.tick(100, true);
    CHECK(f.rect == kTarget);
    CHECK(near(f.contentCover, 0.0f));
}

// Wipe uses the transparent clip and needs neither window capability.
void testWipeIgnoresCapabilities() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Wipe,
                             PlacementMode::DropDownTop));
    pc.setCapabilities(PresentationCapabilities{false, false});

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 1.0f));
    CHECK(near(f.contentCover, 0.0f));
    CHECK(near(f.reveal, 0.0f));

    f = pc.tick(50, true);
    CHECK(near(f.opacity, 1.0f));
    CHECK(near(f.contentCover, 0.0f));
    CHECK(near(f.reveal, 0.5f));
}

// Auto keeps its window motion but moves the fade to the cover layer when the
// platform has no per-window alpha.
void testAutoWithoutWindowAlphaUsesCover() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Auto,
                             PlacementMode::DropDownTop));
    pc.setCapabilities(PresentationCapabilities{false, true});

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(f.rect == kHidden);
    CHECK(near(f.opacity, 1.0f));
    CHECK(near(f.contentCover, 1.0f));

    f = pc.tick(100, true);
    CHECK(f.becameVisible);
    CHECK(f.rect == kTarget);
    CHECK(near(f.contentCover, 0.0f));
}

// Slide reverses from the interpolated offset without a jump.
void testSlideReversesMidShow() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Slide,
                             PlacementMode::DropDownTop));
    pc.requestShow(0, true);
    PresentationFrame f = pc.tick(50, true);
    CHECK(near(f.slideY, -0.5f));

    f = pc.toggle(50, true);
    CHECK(pc.visibility() == Visibility::Hiding);
    CHECK(near(f.slideY, -0.5f));

    f = pc.tick(100, true);
    CHECK(near(f.slideY, -0.75f));

    f = pc.tick(150, true);
    CHECK(f.becameHidden);
    CHECK(f.rect == kTarget);
    CHECK(near(f.slideY, -1.0f));
}

// Wipe settles on a single tick when the animation has no duration.
void testWipeZeroDurationSettles() {
    WindowSpec spec = makeStyledSpec(AnimationStyle::Wipe,
                                     PlacementMode::DropDownTop);
    spec.animation.durationMs = 0;
    PresentationController pc = fresh(spec);

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(f.mapped);
    CHECK(near(f.reveal, 0.0f));

    f = pc.tick(0, true);
    CHECK(f.becameVisible);
    CHECK(near(f.reveal, 1.0f));

    pc.hide(0);
    f = pc.tick(0, true);
    CHECK(f.becameHidden);
    CHECK(near(f.reveal, 0.0f));
}

// A pinned rect dragged off-screen is pulled fully back into the usable area
// when the window is summoned, so the tab-bar controls stay reachable.
void testShowClampsPinnedRectIntoView() {
    PresentationController pc = fresh();

    PresentationFrame f = pc.setUserRect(Rect{1800, 900, 500, 300}, 0);
    CHECK(!f.mapped);
    CHECK(pc.hasUserRect());

    f = pc.requestShow(0, true);
    CHECK(f.mapped);
    f = pc.tick(100, true);
    CHECK(f.becameVisible);
    CHECK(f.rect == (Rect{1420, 780, 500, 300}));
}

// A drag keeps the absolute origin; only a summon pulls it back.
void testSummonClampsVisiblePinnedRect() {
    PresentationController pc = fresh();
    pc.requestShow(0, true);
    pc.tick(100, true);
    CHECK(pc.isVisible());

    pc.setUserRect(Rect{1800, 900, 500, 300}, 200);
    CHECK(pc.rect() == (Rect{1800, 900, 500, 300}));

    const PresentationFrame f = pc.show(300);
    CHECK(f.apply);
    CHECK(f.rect == (Rect{1420, 780, 500, 300}));
}

// Crt keeps the window at its resting geometry and alpha from the first frame:
// everything the user sees is the placeholder layer.
void testCrtKeepsGeometryAndAlpha() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Crt,
                             PlacementMode::DropDownTop));

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(f.mapped);
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 1.0f));
    CHECK(near(f.reveal, 1.0f));
    CHECK(!f.crt.active);  // the first rendered frame comes from the tick

    f = pc.tick(0, true);
    CHECK(f.rect == kTarget);
    CHECK(near(f.opacity, 1.0f));
    CHECK(f.crt.active);
    CHECK(near(f.crt.tube, 0.0f));  // starts as a single scanline
    CHECK(near(f.crt.cover, 1.0f));  // and fully covers the scene
    CHECK(near(f.crt.flash, 0.0f));  // the white comes later, not at once
}

// The three phases are fractions of the eased progress: expand, tear, dissolve.
void testCrtPhases() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Crt,
                             PlacementMode::DropDownTop));
    pc.requestShow(0, true);

    PresentationFrame f = pc.tick(18, true);  // q = 0.18
    CHECK(near(f.crt.tube, 0.18f / 0.35f));
    CHECK(near(f.crt.cover, 1.0f));
    CHECK(near(f.crt.tear, 1.0f));
    CHECK(near(f.crt.flash, 0.0f));  // the picture is still opening

    f = pc.tick(35, true);  // q = 0.35: full height
    CHECK(near(f.crt.tube, 1.0f));
    CHECK(near(f.crt.tear, 0.875f));
    CHECK(near(f.crt.flash, 0.0f));

    f = pc.tick(55, true);  // q = 0.55: the flash peaks as the picture holds
    CHECK(near(f.crt.cover, 1.0f));
    CHECK(near(f.crt.flash, 1.0f));
    CHECK(near(f.crt.tear, 0.375f));

    f = pc.tick(65, true);  // q = 0.65: the placeholder dissolves
    CHECK(f.crt.cover < 1.0f && f.crt.cover > 0.0f);
    CHECK(f.crt.flash > f.crt.cover);  // the white lingers past the picture

    f = pc.tick(100, true);
    CHECK(f.becameVisible);
    CHECK(!f.crt.active);  // settled frames are the real terminal again
    CHECK(pc.isVisible());
}

// A whole animation is reproducible from the seed it started with, and two
// summons pick different patterns.
void testCrtPatternIsSeeded() {
    const WindowSpec spec =
        makeStyledSpec(AnimationStyle::Crt, PlacementMode::DropDownTop);
    PresentationController a = fresh(spec);
    PresentationController b = fresh(spec);
    a.requestShow(1234, false);
    b.requestShow(1234, false);

    PresentationFrame fa = a.tick(1234, false);
    const uint32_t seed = fa.crt.seed;
    CHECK(seed != 0);
    PresentationFrame fb = b.tick(1234, false);
    CHECK(fb.crt.seed == seed);
    for (int i = 0; i < kCrtBandCount; ++i) {
        CHECK(near(fa.crt.bands[i].y, fb.crt.bands[i].y));
        CHECK(near(fa.crt.bands[i].h, fb.crt.bands[i].h));
        CHECK(near(fa.crt.bands[i].dx, fb.crt.bands[i].dx));
    }

    // The seed is fixed for the whole summon, the displacement is not.
    PresentationFrame later = a.tick(1240, false);
    CHECK(later.crt.seed == seed);
    bool moved = false;
    for (int i = 0; i < kCrtBandCount; ++i) {
        if (!near(later.crt.bands[i].dx, fa.crt.bands[i].dx)) moved = true;
    }
    CHECK(moved);

    PresentationController c = fresh(spec);
    const PresentationFrame fc = c.requestShow(1235, false);
    PresentationFrame ft = c.tick(1235, false);
    CHECK(ft.crt.seed != seed);
    (void)fc;
}

// Crt opens on the first press: the placeholder is what covers the shell's
// startup, so there is nothing to wait for.
void testCrtIgnoresPromptWait() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Crt,
                             PlacementMode::DropDownTop));

    const PresentationFrame f = pc.requestShow(1000, false);
    CHECK(pc.visibility() == Visibility::Showing);
    CHECK(!pc.isPendingShow());
    CHECK(f.mapped);

    // Same through the toggle path.
    PresentationController t =
        fresh(makeStyledSpec(AnimationStyle::Crt,
                             PlacementMode::DropDownTop));
    t.toggle(1000, false);
    CHECK(t.visibility() == Visibility::Showing);
    CHECK(!t.isPendingShow());
}

// The placeholder has no meaningful reverse: hiding is immediate, mid-show too.
void testCrtHidesImmediately() {
    PresentationController pc =
        fresh(makeStyledSpec(AnimationStyle::Crt,
                             PlacementMode::DropDownTop));
    pc.requestShow(0, true);
    pc.tick(40, true);
    CHECK(pc.visibility() == Visibility::Showing);

    PresentationFrame f = pc.hide(50);
    CHECK(f.becameHidden);
    CHECK(!f.mapped);
    CHECK(!f.apply);
    CHECK(pc.visibility() == Visibility::Hidden);

    // Toggle mid-show takes the same path.
    PresentationController t =
        fresh(makeStyledSpec(AnimationStyle::Crt,
                             PlacementMode::DropDownTop));
    t.requestShow(0, true);
    t.tick(40, true);
    f = t.toggle(50, true);
    CHECK(f.becameHidden);
    CHECK(t.visibility() == Visibility::Hidden);
}

// Crt keeps the configured window opacity on the frame itself and leaves the
// placeholder's cover/flash as raw layer alphas. The renderer or compositor
// applies the configured opacity once to the whole frame, so a translucent
// popup stays translucent without squaring the placeholder alpha.
void testCrtRespectsOpacity() {
    WindowSpec spec = makeStyledSpec(AnimationStyle::Crt,
                                     PlacementMode::DropDownTop);
    spec.opacity = 0.5f;
    PresentationController pc = fresh(spec);

    PresentationFrame f = pc.requestShow(0, true);
    CHECK(near(f.opacity, 0.5f));
    f = pc.tick(0, true);
    CHECK(near(f.opacity, 0.5f));
    CHECK(near(f.crt.cover, 1.0f));
    CHECK(near(f.crt.flash, 0.0f));

    f = pc.tick(55, true);  // the white peak is still a raw layer alpha
    CHECK(near(f.opacity, 0.5f));
    CHECK(near(f.crt.flash, 1.0f));

    f = pc.tick(65, true);
    CHECK(near(f.opacity, 0.5f));
    const float expectedCover = 1.0f - (0.65f - 0.55f) / 0.45f;
    CHECK(near(f.crt.cover, expectedCover));
}

// animate = false and duration 0 both skip the placeholder entirely.
void testCrtDisabledAndZeroDuration() {
    WindowSpec disabled = makeStyledSpec(AnimationStyle::Crt,
                                         PlacementMode::DropDownTop);
    disabled.animation.enabled = false;
    PresentationController a = fresh(disabled);
    a.requestShow(0, true);
    PresentationFrame f = a.tick(0, true);
    CHECK(f.becameVisible);
    CHECK(!f.crt.active);

    WindowSpec instant = makeStyledSpec(AnimationStyle::Crt,
                                        PlacementMode::DropDownTop);
    instant.animation.durationMs = 0;
    PresentationController b = fresh(instant);
    b.requestShow(0, true);
    f = b.tick(0, true);
    CHECK(f.becameVisible);
    CHECK(!f.crt.active);
    CHECK(b.isVisible());
}

// The pure frame function: phase boundaries, band sanity and the helpers the
// renderer maps into rectangles.
void testCrtFrameMath() {
    const CrtFrame start = computeCrtFrame(7, 0, 0.0f);
    CHECK(near(start.tube, 0.0f));
    CHECK(near(start.tear, 1.0f));
    CHECK(near(start.cover, 1.0f));
    CHECK(near(start.flash, 0.0f));

    const CrtFrame open = computeCrtFrame(7, 0, 0.35f);
    CHECK(near(open.tube, 1.0f));

    const CrtFrame mid = computeCrtFrame(7, 0, 0.5f);
    CHECK(near(mid.tear, 0.5f));

    const CrtFrame settledTear = computeCrtFrame(7, 0, 0.7f);
    CHECK(near(settledTear.tear, 0.0f));

    const CrtFrame end = computeCrtFrame(7, 0, 1.0f);
    CHECK(near(end.cover, 0.0f));
    CHECK(near(end.flash, 0.0f));

    // Bands tile the window without overlapping and never collapse.
    float covered = 0.0f;
    for (int i = 0; i < kCrtBandCount; ++i) {
        const CrtBand& band = end.bands[i];
        CHECK(band.h > 0.0f);
        CHECK(band.y >= 0.0f && band.y < 1.0f);
        if (i > 0) {
            CHECK(near(band.y, end.bands[i - 1].y + end.bands[i - 1].h));
        }
        // Displacement stays inside the stated amplitude.
        CHECK(band.dx >= -1.0f && band.dx <= 1.0f);
        covered += band.h;
    }
    CHECK(near(covered, 1.0f));

    // The tube band is centred, never thinner than two pixels, and full height
    // once expanded.
    const Rect line = crtTubeBand(0.0f, 960, 480);
    CHECK(line.h == 2);
    CHECK(line.y == 239);
    CHECK(line.w == 960);
    CHECK(crtTubeBand(0.5f, 960, 480) == (Rect{0, 120, 960, 240}));
    CHECK(crtTubeBand(1.0f, 960, 480) == (Rect{0, 0, 960, 480}));

    // A slice sits inside its band and cannot leave the window by more than the
    // configured shift.
    for (int i = 0; i < kCrtBandCount; ++i) {
        const Rect bar = crtBarRect(start.bands[i], 1000, 600);
        CHECK(bar.h > 0);
        CHECK(bar.y >= 0 && bar.y + bar.h <= 600);
        CHECK(bar.x >= static_cast<int>(-kCrtMaxShift * 1000) - 1);
        CHECK(bar.w == 1000);
    }
}

// A pin is an absolute rect and lives on its own display: summoning with the
// pointer on another screen must not drag it across.
void testPinnedRectStaysOnItsOwnDisplay() {
    PresentationController pc = fresh();
    pc.setUserRect(Rect{2000, 200, 500, 300}, 0);
    // The pin sits on a second display to the right of the active one.
    pc.setPinnedScreenBounds(Rect{1920, 0, 1920, 1080});

    pc.requestShow(0, true);
    const PresentationFrame f = pc.tick(100, true);
    CHECK(f.becameVisible);
    CHECK(f.rect == (Rect{2000, 200, 500, 300}));
}

// Without a reported pin display the active screen stays the only reference, so
// the pre-existing "pull it back into view" behaviour is preserved.
void testPinnedRectFallsBackToActiveScreen() {
    PresentationController pc = fresh();
    pc.setUserRect(Rect{2000, 200, 500, 300}, 0);

    pc.requestShow(0, true);
    const PresentationFrame f = pc.tick(100, true);
    CHECK(f.becameVisible);
    CHECK(f.rect == (Rect{1420, 200, 500, 300}));
}

// A settings change mid-summon must not restart the placeholder: Crt is driven
// by the eased progress, so re-basing it would snap back to the scanline.
void testCrtRetargetKeepsProgress() {
    const WindowSpec spec =
        makeStyledSpec(AnimationStyle::Crt, PlacementMode::DropDownTop);
    PresentationController pc = fresh(spec);
    pc.requestShow(0, true);
    PresentationFrame f = pc.tick(50, true);
    CHECK(near(f.crt.tube, 1.0f));
    CHECK(near(f.crt.tear, 0.5f));

    WindowSpec next = spec;
    next.opacity = 0.6f;
    pc.setSpec(next, 50);

    f = pc.tick(51, true);
    CHECK(near(f.crt.tube, 1.0f));  // still expanded, not a fresh scanline
    CHECK(near(f.opacity, 0.6f));
    // The placeholder layer stays raw; opacity is applied once to the frame.
    CHECK(near(f.crt.cover, 1.0f));

    // The same holds for a content-size change mid-summon.
    f = pc.setContentSize(1200, 600, 51);
    f = pc.tick(52, true);
    CHECK(near(f.crt.tube, 1.0f));
}

// Crt draws its own layer and never moves the window, so it needs neither
// window alpha nor window positioning: the frames are identical either way.
void testCrtIgnoresCapabilities() {
    const WindowSpec spec =
        makeStyledSpec(AnimationStyle::Crt, PlacementMode::DropDownTop);
    PresentationController none = fresh(spec);
    none.setCapabilities(PresentationCapabilities{false, false});
    none.requestShow(0, false);
    const PresentationFrame a = none.tick(50, true);

    PresentationController both = fresh(spec);
    both.setCapabilities(PresentationCapabilities{true, true});
    both.requestShow(0, false);
    const PresentationFrame b = both.tick(50, true);

    CHECK(near(a.opacity, b.opacity));
    CHECK(near(a.contentCover, 0.0f));
    CHECK(near(b.contentCover, 0.0f));
    CHECK(near(a.reveal, 1.0f));
    CHECK(a.rect == b.rect);
    CHECK(near(a.crt.tube, b.crt.tube));
    CHECK(near(a.crt.cover, b.crt.cover));
    CHECK(near(a.crt.flash, b.crt.flash));
}

void testSteadyStateNoOps() {
    PresentationController pc = fresh();

    pc.show(0);
    CHECK(pc.visibility() == Visibility::Showing);
    PresentationFrame f = pc.show(10);
    CHECK(pc.visibility() == Visibility::Showing);
    CHECK(!f.apply);
    CHECK(f.rect == kHidden);  // still at the start of the show

    pc.hide(20);
    CHECK(pc.visibility() == Visibility::Hiding);
    f = pc.hide(30);
    CHECK(pc.visibility() == Visibility::Hiding);
    CHECK(!f.apply);

    // Hiding a window that is already hidden is a no-op and cannot map it.
    PresentationController hidden = fresh();
    f = hidden.hide(0);
    CHECK(hidden.visibility() == Visibility::Hidden);
    CHECK(!f.mapped);
    CHECK(!f.apply);

    // A request while settled visible is a no-op and must not queue a show.
    PresentationController visible = fresh();
    visible.requestShow(0, true);
    visible.tick(100, true);
    CHECK(visible.isVisible());
    f = visible.requestShow(200, false);
    CHECK(visible.isVisible());
    CHECK(!visible.isPendingShow());
    CHECK(!f.apply);
}

// Every animation style's first presented frame hides the terminal scene
// behind transparency, a zero reveal, a fully-off viewport or opaque cover;
// the reveal frame contributes pixels again. This is what lets the first
// frame skip the grid without flickering when the content appears.
void testAnimationFirstFrameVisibility() {
    for (AnimationStyle style :
         {AnimationStyle::Auto, AnimationStyle::Fade, AnimationStyle::Scale,
          AnimationStyle::Slide, AnimationStyle::Wipe, AnimationStyle::Crt}) {
        for (bool nativeAlpha : {true, false}) {
            WindowSpec spec = makeSpec();
            spec.animation.style = style;
            spec.opacity = 0.7f;
            PresentationController pc;
            pc.setScreenBounds(kScreen);
            pc.setContentSize(960, 480, 0);
            pc.reset(spec);
            PresentationCapabilities caps;
            caps.windowAlpha = nativeAlpha;
            caps.windowPosition = true;
            pc.setCapabilities(caps);

            pc.requestShow(1000, true);
            PresentationFrame first = pc.tick(1000, true);
            CHECK(pc.isAnimating());
            CHECK(!presentationContentVisible(first));

            // 90% through the 100ms linear transition: past every extreme.
            PresentationFrame reveal = pc.tick(1090, true);
            CHECK(pc.isAnimating());
            CHECK(presentationContentVisible(reveal));

            // Settled frame stays fully visible at the configured opacity.
            PresentationFrame settled = pc.tick(1100, true);
            CHECK(pc.isVisible());
            CHECK(presentationContentVisible(settled));
            CHECK(near(settled.opacity, 0.7f));
        }
    }
}

// Alert policy: either popterm window counts as app focus, visual bells stay
// silent while focused, and an unavailable audible path falls back to the
// visible alert instead of failing silently.
void testAlertPolicy() {
    CHECK(appHasFocus(true, false, false));
    CHECK(appHasFocus(false, true, true));
    CHECK(!appHasFocus(false, false, false));
    CHECK(!appHasFocus(false, true, false));
    CHECK(!appHasFocus(false, false, true));

    CHECK(bellAction(BellMode::Off, false, true) == BellAction::None);
    CHECK(bellAction(BellMode::Off, false, false) == BellAction::None);
    CHECK(bellAction(BellMode::Visual, false, true) ==
          BellAction::VisualAlert);
    CHECK(bellAction(BellMode::Visual, true, true) == BellAction::None);
    // Settings window focused: the popup itself is unfocused, but the app is
    // focused, so a visual bell must not fire.
    const bool appFocusedThroughSettings = appHasFocus(false, true, true);
    CHECK(bellAction(BellMode::Visual, appFocusedThroughSettings, true) ==
          BellAction::None);
    CHECK(bellAction(BellMode::Audible, false, true) == BellAction::Beep);
    CHECK(bellAction(BellMode::Audible, true, true) == BellAction::Beep);
    CHECK(bellAction(BellMode::Audible, false, false) ==
          BellAction::VisualAlert);
    CHECK(bellAction(BellMode::Audible, true, false) ==
          BellAction::VisualAlert);

    CHECK(shouldAlertForNotification(true, false));
    CHECK(!shouldAlertForNotification(false, false));
    CHECK(!shouldAlertForNotification(true, true));
    CHECK(!shouldAlertForNotification(true, appFocusedThroughSettings));

    const std::string_view message = audibleBellFallbackMessage();
    CHECK(message.find("[term] bell") != std::string_view::npos);
    CHECK(message.find("visual") != std::string_view::npos);
    CHECK(message.find("POPTERM_XWAYLAND=1") != std::string_view::npos);
}

}  // namespace

int main() {
    testAlertPolicy();
    testAnimationFirstFrameVisibility();
    testToggleReversesMidShow();
    testToggleReversesMidHide();
    testShowWaitsForPromptOutput();
    testSecondToggleWhileWaitingShowsNow();
    testHideCancelsQueuedShow();
    testFocusLossHideDelay();
    testFocusGainedCancelsHideDelay();
    testExplicitShowCancelsHideDelay();
    testContentSizeRetargetsDuringShow();
    testContentSizeRetargetsDuringHide();
    testSetSpecRetargetsDuringShow();
    testResizeSnapsWhileVisible();
    testSpecSnapsWhileVisible();
    testUserRectPinsVisibleWindow();
    testUserRectSurvivesHideShow();
    testPlacementChangeClearsUserRect();
    testMarginChangeClearsUserRect();
    testSameSpecKeepsUserRect();
    testUserRectClampsSizeNotOrigin();
    testUserRectWhileHidden();
    testResetClearsUserRect();
    testZoomFillsScreenAndRestores();
    testZoomSurvivesHideShow();
    testMoveWhileZoomedKeepsZoomFrame();
    testScreenBoundsChangeRetargetsVisibleAndZoom();
    testPinnedBoundsChangeUpdatesVisibleClamp();
    testResizeLeavesZoomMode();
    testDisabledAnimationSettlesImmediately();
    testZeroDurationSettlesImmediately();
    testFadeStyleKeepsTargetRect();
    testScaleStyleShrinksAroundTarget();
    testAutoCenterStillScales();
    testFixedWindowScaleOutBackStaysInTarget();
    testWindowGeometryForFrame();
    testWindowResizeScaleOutBackStillOvershoots();
    testSlideStyleSlidesContentFromTop();
    testWipeStyleRevealsInPlace();
    testWipeStyleHidesInReverse();
    testSlideIgnoresPositionCapability();
    testSlideWithoutWindowAlphaKeepsOffsets();
    testAutoWithoutWindowAlphaUsesCover();
    testSlideReversesMidShow();
    testWipeZeroDurationSettles();
    testFadeWithoutWindowAlphaUsesContentCover();
    testContentCoverRespectsConfiguredOpacity();
    testScaleWithoutWindowAlphaKeepsGeometry();
    testWipeIgnoresCapabilities();
    testShowClampsPinnedRectIntoView();
    testSummonClampsVisiblePinnedRect();
    testCrtKeepsGeometryAndAlpha();
    testCrtPhases();
    testCrtPatternIsSeeded();
    testCrtIgnoresPromptWait();
    testCrtHidesImmediately();
    testCrtRespectsOpacity();
    testCrtDisabledAndZeroDuration();
    testCrtFrameMath();
    testPinnedRectStaysOnItsOwnDisplay();
    testPinnedRectFallsBackToActiveScreen();
    testCrtRetargetKeepsProgress();
    testCrtIgnoresCapabilities();
    testSteadyStateNoOps();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
