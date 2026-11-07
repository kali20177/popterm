// PresentationController: clock-injected visibility state machine. No SDL.
#include <cmath>
#include <cstdio>
#include <cstdlib>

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

}  // namespace

int main() {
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
    testDisabledAnimationSettlesImmediately();
    testZeroDurationSettlesImmediately();
    testSteadyStateNoOps();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
