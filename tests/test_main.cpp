// Pure-math tests for placements and transitions. No SDL / no terminal needed.
#include <cstdio>
#include <cstdlib>

#include "app/AppInput.h"
#include "core/Attention.h"
#include "core/Selection.h"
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
        {.row = 0, .startCol = 1, .endRow = 0, .endCol = 2},
        {.row = 2, .startCol = 5, .endRow = 2, .endCol = 7},
        {.row = 2, .startCol = 9, .endRow = 2, .endCol = 9},
        {.row = 5, .startCol = 0, .endRow = 7, .endCol = 3},  // soft wrap
        {.row = 9, .startCol = 4, .endRow = 9, .endCol = 4},
    };
    const std::span<const SearchMatch> all(matches);

    CHECK(nearestSearchMatch(all, 2, 9) == 2);
    CHECK(nearestSearchMatch(all, 2, 7) == 1);  // column tie -> earlier match
    CHECK(nearestSearchMatch(all, 3, 0) == 1);  // nearest row wins
    CHECK(nearestSearchMatch(all, -4, 0) == 0);
    CHECK(nearestSearchMatch({}, 0, 0) == -1);

    CHECK(searchMatchSpanRows(all) == 3);
    CHECK(searchMatchSpanRows({}) == 1);

    auto range = visibleSearchMatchRange(all, 2, 7, 1);  // start rows in [2, 9)
    CHECK(range.first == 1);
    CHECK(range.second == 4);
    // The wrapping match starts one row above the viewport but reaches it.
    range = visibleSearchMatchRange(all, 6, 2, 3);
    CHECK(range.first == 3);
    CHECK(range.second == 4);
    range = visibleSearchMatchRange(all, 100, 3, 3);  // past the end
    CHECK(range.first == 5);
    CHECK(range.second == 5);
    range = visibleSearchMatchRange(all, -10, 5, 3);  // before the first row
    CHECK(range.first == 0);
    CHECK(range.second == 0);
    range = visibleSearchMatchRange({}, 0, 10, 1);
    CHECK(range.first == 0);
    CHECK(range.second == 0);
}

// A wrapping match is painted on every row it covers, clipped to the viewport,
// and the result stays sorted by display row for GridPainter.
void testSearchHighlightRows() {
    const SearchMatch wrapped[] = {
        {.row = 5, .startCol = 2, .endRow = 7, .endCol = 3},
    };
    const std::span<const SearchMatch> span(wrapped);
    const int spanRows = searchMatchSpanRows(span);
    CHECK(spanRows == 3);

    // Viewport rows 6..9: the match starts one row above. The first visible
    // row is a full-width continuation row; the last one ends at endCol.
    auto highlights = visibleSearchHighlights(span, 6, 4, 10, 0, spanRows);
    CHECK(highlights.size() == 2);
    if (highlights.size() == 2) {
        CHECK(highlights[0].row == 0);
        CHECK(highlights[0].startCol == 0 && highlights[0].endCol == 9);
        CHECK(highlights[0].current);
        CHECK(highlights[1].row == 1);
        CHECK(highlights[1].startCol == 0 && highlights[1].endCol == 3);
        CHECK(highlights[1].current);
    }

    // A viewport showing only the wrapped-into row still gets its part.
    highlights = visibleSearchHighlights(span, 7, 1, 10, -1, spanRows);
    CHECK(highlights.size() == 1);
    if (highlights.size() == 1) {
        CHECK(highlights[0].row == 0 && highlights[0].startCol == 0 &&
              highlights[0].endCol == 3 && !highlights[0].current);
    }

    // A later match that starts inside a wrapping match's rows is still
    // emitted after the wrapping match's earlier rows.
    const SearchMatch overlapping[] = {
        {.row = 0, .startCol = 4, .endRow = 2, .endCol = 1},
        {.row = 1, .startCol = 2, .endRow = 1, .endCol = 3},
    };
    highlights = visibleSearchHighlights(overlapping, 0, 3, 10, 0, 3);
    CHECK(highlights.size() == 4);
    if (highlights.size() == 4) {
        CHECK(highlights[0].row == 0 && highlights[0].startCol == 4 &&
              highlights[0].endCol == 9 && highlights[0].current);
        CHECK(highlights[1].row == 1 && highlights[1].startCol == 0 &&
              highlights[1].endCol == 9 && highlights[1].current);
        CHECK(highlights[2].row == 1 && highlights[2].startCol == 2 &&
              highlights[2].endCol == 3 && !highlights[2].current);
        CHECK(highlights[3].row == 2 && highlights[3].startCol == 0 &&
              highlights[3].endCol == 1 && highlights[3].current);
    }

    // Degenerate inputs paint nothing.
    CHECK(visibleSearchHighlights({}, 0, 10, 10, 0, 1).empty());
    CHECK(visibleSearchHighlights(span, 0, 0, 10, 0, spanRows).empty());
    CHECK(visibleSearchHighlights(span, 0, 10, 0, 0, spanRows).empty());
}

// Rebuilding highlights into the same vector keeps its capacity across frames.
void testSearchHighlightReuse() {
    const SearchMatch wrapped[] = {
        {.row = 5, .startCol = 2, .endRow = 7, .endCol = 3},
    };
    const std::span<const SearchMatch> span(wrapped);
    const int spanRows = searchMatchSpanRows(span);
    std::vector<SearchHighlight> out;
    visibleSearchHighlightsInto(span, 6, 4, 10, 0, spanRows, out);
    CHECK(out.size() == 2);
    const SearchHighlight* data = out.data();
    const size_t capacity = out.capacity();
    visibleSearchHighlightsInto(span, 6, 4, 10, 0, spanRows, out);
    CHECK(out.size() == 2);
    CHECK(out.data() == data);
    CHECK(out.capacity() == capacity);

    visibleSearchHighlightsInto({}, 0, 10, 10, 0, 1, out);
    CHECK(out.empty());
    CHECK(out.capacity() == capacity);
}

// Absolute-row selection: normalisation, one-cell word/line hits, clamping
// into the grid, scrollback eviction and display-row translation. These are
// the pure decisions App only wires pointer/keyboard events into.
void testSelectionModel() {
    Selection none;
    CHECK(!none.active);
    CHECK(!selectionHasContent(none));

    Selection drag;
    drag.active = true;
    drag.paneId = 7;
    drag.anchor = SelectionPoint{5, 3};
    drag.end = SelectionPoint{2, 8};
    const SelectionRange range = normalizedSelection(drag);
    CHECK(range.startRow == 2 && range.startCol == 8);
    CHECK(range.endRow == 5 && range.endCol == 3);
    CHECK(!range.empty());
    CHECK(selectionHasContent(drag));

    // A plain one-cell drag selects nothing; a word/line hit on one cell is
    // still a real selection the copy menu can act on.
    Selection oneCell;
    oneCell.active = true;
    oneCell.anchor = SelectionPoint{4, 4};
    oneCell.end = SelectionPoint{4, 4};
    oneCell.clicks = 1;
    CHECK(normalizedSelection(oneCell).empty());
    CHECK(!selectionHasContent(oneCell));
    oneCell.clicks = 2;
    CHECK(selectionHasContent(oneCell));

    Selection moving;
    moving.active = true;
    moving.anchor = SelectionPoint{3, 1};
    moving.end = SelectionPoint{3, 1};
    CHECK(moveSelectionEnd(moving, 50, -2, 0, 9, 5));
    CHECK(moving.end.row == 9 && moving.end.col == 0);
    CHECK(moveSelectionEnd(moving, -4, 8, 0, 9, 5));
    CHECK(moving.end.row == 0 && moving.end.col == 4);
    CHECK(!moveSelectionEnd(moving, 0, 0, 2, 1, 5));
    CHECK(!moveSelectionEnd(moving, 0, 0, 0, 9, 0));

    // Display translation: clipped at both edges, an outside range paints
    // nothing, and the fully visible case keeps its columns.
    Selection display;
    display.active = true;
    display.anchor = SelectionPoint{10, 2};
    display.end = SelectionPoint{14, 3};
    auto visible = selectionToDisplay(display, 12, 3, 10);
    CHECK(visible.has_value());
    if (visible) {
        CHECK(visible->startY == 0 && visible->startX == 0);
        CHECK(visible->endY == 2 && visible->endX == 3);
    }
    visible = selectionToDisplay(display, 8, 4, 10);
    CHECK(visible.has_value());
    if (visible) {
        CHECK(visible->startY == 2 && visible->endY == 3);
        CHECK(visible->startX == 2 && visible->endX == 9);
    }
    CHECK(!selectionToDisplay(display, 20, 3, 10));
    CHECK(!selectionToDisplay(display, 0, 5, 10));
    CHECK(!selectionToDisplay(display, 0, 0, 10));

    CHECK(selectionDisplayRow(95, 100, 10) == 5);
    CHECK(selectionAbsoluteRow(5, 100, 10) == 95);
    CHECK(selectionDisplayRow(123, 0, 0) == 123);

    // Eviction: rows above the selection shift it up, a prefix eviction
    // clamps it to the surviving text, a complete eviction clears it.
    Selection shifted;
    shifted.active = true;
    shifted.anchor = SelectionPoint{10, 2};
    shifted.end = SelectionPoint{14, 3};
    CHECK(evictSelection(shifted, 3) == SelectionEviction::Shifted);
    CHECK(shifted.active);
    CHECK(shifted.anchor.row == 7 && shifted.end.row == 11);
    CHECK(shifted.anchor.col == 2 && shifted.end.col == 3);

    Selection clamped;
    clamped.active = true;
    clamped.anchor = SelectionPoint{1, 8};
    clamped.end = SelectionPoint{4, 3};
    // A selected row was evicted: the spec clears the whole selection rather
    // than copying a clamped suffix the user did not select.
    CHECK(evictSelection(clamped, 3) == SelectionEviction::Cleared);
    CHECK(!clamped.active);

    // A selection starting on the first surviving row is untouched text and
    // shifts up by the evicted count.
    Selection boundary;
    boundary.active = true;
    boundary.anchor = SelectionPoint{3, 2};
    boundary.end = SelectionPoint{4, 3};
    CHECK(evictSelection(boundary, 3) == SelectionEviction::Shifted);
    CHECK(boundary.anchor.row == 0 && boundary.end.row == 1);
    CHECK(evictSelection(boundary, 0) == SelectionEviction::Unchanged);

    Selection gone;
    gone.active = true;
    gone.anchor = SelectionPoint{0, 0};
    gone.end = SelectionPoint{2, 4};
    CHECK(evictSelection(gone, 3) == SelectionEviction::Cleared);
    CHECK(!gone.active);

    Selection outside;
    outside.active = true;
    outside.anchor = SelectionPoint{-4, 2};
    outside.end = SelectionPoint{30, 2};
    CHECK(clampSelection(outside, 0, 9, 10) ==
          SelectionEviction::Clamped);
    CHECK(normalizedSelection(outside).startRow == 0);
    CHECK(normalizedSelection(outside).endRow == 9);
    CHECK(normalizedSelection(outside).endCol == 9);
    Selection away;
    away.active = true;
    away.anchor = SelectionPoint{20, 0};
    away.end = SelectionPoint{21, 0};
    CHECK(clampSelection(away, 0, 9, 10) == SelectionEviction::Cleared);
    CHECK(!away.active);

    CHECK(selectionScrollStep(GridRegion::Above) == 1);
    CHECK(selectionScrollStep(GridRegion::Below) == -1);
    CHECK(selectionScrollStep(GridRegion::Inside) == 0);
    CHECK(selectionAutoscrollActive(GridRegion::Above, false));
    CHECK(selectionAutoscrollActive(GridRegion::Below, false));
    CHECK(!selectionAutoscrollActive(GridRegion::Above, true));
    CHECK(!selectionAutoscrollActive(GridRegion::Inside, false));
}

// The in-app attention border starts fully visible and decays to zero at the
// documented lifetime, so callers can rely on the expiry without guessing.
void testAttentionPulse() {
    CHECK(attentionPulse(0) == 1.0f);
    CHECK(attentionPulse(kAttentionDurationMs) == 0.0f);
    CHECK(attentionPulse(kAttentionDurationMs + 1000) == 0.0f);

    for (uint64_t elapsed = 0; elapsed < kAttentionDurationMs; elapsed += 50) {
        const float value = attentionPulse(elapsed);
        CHECK(value >= 0.0f && value <= 1.0f);
        if (elapsed > kAttentionDurationMs / 2) CHECK(value <= 0.5f);
    }
    // Halfway through the lifetime the first pulse has faded back to half.
    CHECK(attentionPulse(kAttentionDurationMs / 2) > 0.49f);
    CHECK(attentionPulse(kAttentionDurationMs / 2) < 0.51f);
    // The tail of the pulse is visible but weak enough not to linger.
    const float tail = attentionPulse(kAttentionDurationMs - 100);
    CHECK(tail > 0.0f);
    CHECK(tail < 0.15f);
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
    testSearchHighlightRows();
    testSearchHighlightReuse();
    testSelectionModel();
    testAttentionPulse();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
