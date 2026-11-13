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

    const TransitionEnds hidden = computeHiddenState(
        PlacementMode::DropDownTop, target, screen, 8, 1.0f,
        AnimationStyle::Auto, 1.0f);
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

    const TransitionEnds l = computeHiddenState(
        PlacementMode::SlideFromLeft, left, screen, 12, 1.0f,
        AnimationStyle::Auto, 1.0f);
    const TransitionEnds r = computeHiddenState(
        PlacementMode::SlideFromRight, right, screen, 12, 1.0f,
        AnimationStyle::Auto, 1.0f);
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

// Explicit slide is renderer-level: the rect never moves, only the scene
// offset encodes the placement's direction.
void testSlideStyleDirections() {
    const Rect screen{0, 0, 1920, 1080};
    const Rect target{480, 200, 960, 480};

    const TransitionEnds top =
        computeHiddenState(PlacementMode::DropDownTop, target, screen, 8, 1.0f,
                           AnimationStyle::Slide, 1.0f);
    const TransitionEnds bottom =
        computeHiddenState(PlacementMode::SlideFromBottom, target, screen, 8,
                           1.0f, AnimationStyle::Slide, 1.0f);
    const TransitionEnds left =
        computeHiddenState(PlacementMode::SlideFromLeft, target, screen, 8,
                           1.0f, AnimationStyle::Slide, 1.0f);
    const TransitionEnds right =
        computeHiddenState(PlacementMode::SlideFromRight, target, screen, 8,
                           1.0f, AnimationStyle::Slide, 1.0f);

    CHECK(top.rect == target);
    CHECK(top.slideY == -1.0f);
    CHECK(bottom.rect == target);
    CHECK(bottom.slideY == 1.0f);
    CHECK(left.rect == target);
    CHECK(left.slideX == -1.0f);
    CHECK(right.rect == target);
    CHECK(right.slideX == 1.0f);
    CHECK(top.opacity == 0.0f);
}

void testTransitionProgress() {
    AnimationSpec spec;
    spec.enabled = true;
    spec.durationMs = 100;
    spec.ease = Ease::Linear;

    Transition tr;
    tr.begin(TransitionEnds{Rect{0, -100, 100, 100}, 0.0f, 1.0f},
             TransitionEnds{Rect{0, 0, 100, 100}, 1.0f, 1.0f}, 1000, spec);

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
    // Cluster parts libvterm merges into the base cell take no column either.
    CHECK(codepointCellWidth(0x200D) == 0);   // zero-width joiner
    CHECK(codepointCellWidth(0xFE0F) == 0);   // variation selector 16
    CHECK(codepointCellWidth(0x200B) == 0);   // zero-width space
    CHECK(codepointCellWidth(0xE0100) == 0);  // variation selector 17
}

void testInputHelpers() {
    // Contract: the action fires on the initial press only, while a matched
    // chord is consumed on both press and repeat so its auto-repeat can never
    // leak into the shell. Unmatched keys are never consumed and keep their
    // normal terminal repeat.
    CHECK(bindingAllowed(false));  // initial press: run the action
    CHECK(!bindingAllowed(true));  // auto-repeat: swallow only
    CHECK(bindingConsumed(true, false));    // press of a bound chord
    CHECK(bindingConsumed(true, true));     // repeat of a bound chord
    CHECK(!bindingConsumed(false, false));  // unmatched: terminal input
    CHECK(!bindingConsumed(false, true));   // unmatched repeat: terminal input
    // keyRepeat is deliberately irrelevant to the consume decision.
    CHECK(bindingConsumed(true, false) == bindingConsumed(true, true));
    CHECK(bindingConsumed(false, false) == bindingConsumed(false, true));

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

    // Key-up ownership: while search is open every release is swallowed, and
    // a release whose press search consumed stays swallowed after Escape
    // closed the field.
    CHECK(!keyUpOwnedBySearch(false, false));
    CHECK(keyUpOwnedBySearch(true, false));
    CHECK(keyUpOwnedBySearch(false, true));
    CHECK(keyUpOwnedBySearch(true, true));
}

// Search output refresh: keep the current match by nearest row/column and
// translate only the visible row range when the scrollback grows under it.
void testSearchHelpers() {
    const SearchMatch matches[] = {
        {.row = 0, .startCol = 1, .endCol = 2},
        {.row = 2, .startCol = 5, .endCol = 7},
        {.row = 2, .startCol = 9, .endCol = 9},
        {.row = 5, .startCol = 0, .endCol = 3},
        {.row = 9, .startCol = 4, .endCol = 4},
    };
    const std::span<const SearchMatch> all(matches);

    CHECK(nearestSearchMatch(all, 2, 9) == 2);
    CHECK(nearestSearchMatch(all, 2, 7) == 1);  // column tie -> earlier match
    CHECK(nearestSearchMatch(all, 3, 0) == 1);  // nearest row wins
    CHECK(nearestSearchMatch(all, -4, 0) == 0);
    CHECK(nearestSearchMatch({}, 0, 0) == -1);

    auto range = visibleSearchMatchRange(all, 2, 7);  // rows [2, 9)
    CHECK(range.first == 1);
    CHECK(range.second == 4);
    range = visibleSearchMatchRange(all, 10, 3);  // past the end
    CHECK(range.first == 5);
    CHECK(range.second == 5);
    range = visibleSearchMatchRange(all, -10, 5);  // before the first row
    CHECK(range.first == 0);
    CHECK(range.second == 0);
    range = visibleSearchMatchRange({}, 0, 10);
    CHECK(range.first == 0);
    CHECK(range.second == 0);
}

}  // namespace

int main() {
    testEasing();
    testCenteredTarget();
    testDropDownStartsAboveScreen();
    testSlideSides();
    testSlideStyleDirections();
    testClampToScreen();
    testTransitionProgress();
    testCodepointWidth();
    testInputHelpers();
    testSearchHelpers();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
