// Pure-math tests for placements and transitions. No SDL / no terminal needed.
#include <cstdio>
#include <cstdlib>

#include "app/AppInput.h"
#include "core/Transition.h"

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

void testEasing() {
    CHECK(easeValue(Ease::Linear, 0.0f) == 0.0f);
    CHECK(easeValue(Ease::Linear, 1.0f) == 1.0f);
    CHECK(easeValue(Ease::OutCubic, 0.0f) == 0.0f);
    CHECK(easeValue(Ease::OutCubic, 1.0f) == 1.0f);
    // Monotonic for the common easings.
    for (Ease e : {Ease::Linear, Ease::OutCubic, Ease::OutQuint,
                   Ease::InOutCubic}) {
        float prev = -1.0f;
        for (int i = 0; i <= 20; ++i) {
            float v = easeValue(e, i / 20.0f);
            CHECK(v + 1e-4f >= prev);
            prev = v;
        }
    }
}

void testCenteredTarget() {
    const Rect screen{0, 25, 1920, 1055};  // menu bar excluded
    const Rect t = computeTargetRect(PlacementMode::Center, screen, 960, 480,
                                     10, 16);
    CHECK(t.w == 960);
    CHECK(t.h == 480);
    CHECK(t.x == (1920 - 960) / 2);
    CHECK(t.y == 25 + (1055 - 480) / 3);
}

void testDropDownStartsAboveScreen() {
    const Rect screen{0, 25, 1920, 1055};
    const Rect target = computeTargetRect(PlacementMode::DropDownTop, screen,
                                          960, 480, 8, 16);
    CHECK(target.x == (1920 - 960) / 2);
    CHECK(target.y == 25 + 8);

    const TransitionEnds hidden =
        computeHiddenState(PlacementMode::DropDownTop, target, screen, 8, 1.0f);
    CHECK(hidden.rect.y + hidden.rect.h <= screen.y);
    CHECK(hidden.opacity == 0.0f);
}

void testSlideSides() {
    const Rect screen{0, 0, 1920, 1080};
    const Rect left = computeTargetRect(PlacementMode::SlideFromLeft, screen,
                                        800, 600, 12, 16);
    const Rect right = computeTargetRect(PlacementMode::SlideFromRight, screen,
                                         800, 600, 12, 16);
    CHECK(left.x == 12);
    CHECK(right.x == 1920 - 800 - 12);

    const TransitionEnds l =
        computeHiddenState(PlacementMode::SlideFromLeft, left, screen, 12, 1.0f);
    const TransitionEnds r =
        computeHiddenState(PlacementMode::SlideFromRight, right, screen, 12, 1.0f);
    CHECK(l.rect.x + l.rect.w <= 0);
    CHECK(r.rect.x >= screen.w);
}

void testClampToScreen() {
    const Rect screen{0, 25, 1280, 775};
    const Rect t = computeTargetRect(PlacementMode::Center, screen, 4000, 4000,
                                     0, 8);
    CHECK(t.w <= screen.w);
    CHECK(t.h <= screen.h);
    CHECK(t.x >= screen.x);
    CHECK(t.y >= screen.y);
}

void testTransitionProgress() {
    AnimationSpec spec;
    spec.enabled = true;
    spec.durationMs = 100;
    spec.ease = Ease::Linear;

    Transition tr;
    tr.begin(Rect{0, -100, 100, 100}, 0.0f, Rect{0, 0, 100, 100}, 1.0f, 1000,
             spec);

    tr.update(1000);
    CHECK(tr.progress() == 0.0f);
    CHECK(tr.rect().y == -100);

    tr.update(1050);
    CHECK(tr.running());
    CHECK(tr.progress() == 0.5f);
    CHECK(tr.rect().y == -50);

    tr.update(1100);
    CHECK(!tr.running());
    CHECK(tr.rect().y == 0);
    CHECK(tr.opacity() == 1.0f);
}

void testCodepointWidth() {
    CHECK(codepointCellWidth('A') == 1);
    CHECK(codepointCellWidth(' ') == 1);
    CHECK(codepointCellWidth(0x4F60) == 2);   // 你
    CHECK(codepointCellWidth(0x3042) == 2);   // あ
    CHECK(codepointCellWidth(0xAC00) == 2);   // 가
    CHECK(codepointCellWidth(0x1F600) == 2);  // 😀
    CHECK(codepointCellWidth(0x0301) == 0);   // combining acute
    CHECK(codepointCellWidth(0x0007) == 0);   // BEL
}

void testInputHelpers() {
    // Bindings fire on the physical press only, but a matched chord is always
    // consumed: its auto-repeat must never leak into the shell. Unmatched keys
    // keep their normal terminal repeat.
    CHECK(bindingAllowed(false));
    CHECK(!bindingAllowed(true));
    CHECK(bindingConsumed(true, false));
    CHECK(bindingConsumed(true, true));    // repeat of a bound chord: swallowed
    CHECK(!bindingConsumed(false, false)); // unmatched: terminal input
    CHECK(!bindingConsumed(false, true));  // unmatched repeat: terminal input

    // The active tab always paints its cross, so a click there closes even
    // without a fresh hover. An idle tab only closes when its cross was
    // already hovered; otherwise the click activates it.
    CHECK(tabBarClickCloses(3, 0, 3));   // active tab, no hover -> close
    CHECK(tabBarClickCloses(3, 3, 0));   // idle tab, matching hover -> close
    CHECK(tabBarClickCloses(3, 3, 3));   // active and hovered -> close
    CHECK(!tabBarClickCloses(3, 0, 1));  // idle tab, no hover -> activate
    CHECK(!tabBarClickCloses(3, 4, 1));  // hover belongs to another tab
    CHECK(!tabBarClickCloses(0, 0, 0));  // no tab id -> never a close

    // Context menu metrics are derived from the widest current label so a
    // language switch cannot leave text overflowing the panel.
    CHECK(contextMenuItemHeight(18) == 28);
    CHECK(contextMenuItemHeight(10) == 26);
    CHECK(contextMenuWidth(8, 40) == 64);   // 40 + 2*12 padding
    CHECK(contextMenuWidth(8, 0) == 56);    // 4 cells * 8 px + padding
    CHECK(contextMenuWidth(0, 10) == 34);   // degenerate cell width is 1
    CHECK(contextMenuWidth(8, -5) == 56);   // negative label width is ignored
}

}  // namespace

int main() {
    testEasing();
    testCenteredTarget();
    testDropDownStartsAboveScreen();
    testSlideSides();
    testClampToScreen();
    testTransitionProgress();
    testCodepointWidth();
    testInputHelpers();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
