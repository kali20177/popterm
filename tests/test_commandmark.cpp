// Command-mark anchoring math: eviction and resize-reflow remapping as pure
// integer functions. No SDL, no engine -- the same seam the scrollbar tests
// use, so the anchor rules stay testable without a terminal.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <vector>

#include "core/CommandMark.h"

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

void testEvictionEmpty() {
    const std::vector<CommandMark> none;
    CHECK(marksAfterEviction(none, 5).empty());
    CHECK(marksAfterEviction(none, 0).empty());
}

void testEvictionDropsAndShifts() {
    // D exits carry the exit code; A/B/C must keep event and zero exit.
    const std::vector<CommandMark> marks = {
        CommandMark{0, MarkEvent::PromptStart, 0},
        CommandMark{1, MarkEvent::CommandDone, 42},
        CommandMark{3, MarkEvent::PromptEnd, 0},
        CommandMark{7, MarkEvent::CommandDone, 9},
    };

    // Nothing evicted: identical copy.
    const std::vector<CommandMark> untouched = marksAfterEviction(marks, 0);
    CHECK(untouched.size() == marks.size());
    for (size_t i = 0; i < marks.size(); ++i) {
        CHECK(untouched[i].row == marks[i].row);
        CHECK(untouched[i].event == marks[i].event);
        CHECK(untouched[i].exitCode == marks[i].exitCode);
    }

    // Rows 0..2 are gone; row 3 lands on row 0 (the boundary stays).
    const std::vector<CommandMark> evicted = marksAfterEviction(marks, 3);
    CHECK(evicted.size() == 2);
    if (evicted.size() == 2) {
        CHECK(evicted[0].event == MarkEvent::PromptEnd);
        CHECK(evicted[0].row == 0);
        CHECK(evicted[1].row == 4);
        CHECK(evicted[1].exitCode == 9);
    }

    // Evicting everything leaves nothing.
    CHECK(marksAfterEviction(marks, 100).empty());
}

void testReflowHistoryRowsNeverMove() {
    // Marks inside history keep their absolute row: reflow only re-wraps the
    // live grid and moves rows at the history/grid boundary, which preserves
    // every row's distance from the oldest history line.
    const std::vector<ReflowLine> lines = {
        ReflowLine{0, 2, 1}, ReflowLine{2, 1, 1}, ReflowLine{3, 1, 2}};
    CHECK(remapMarkAfterReflow(lines, 4, 4, 10, 5, -1) == 5);
    CHECK(remapMarkAfterReflow(lines, 4, 4, 10, 0, -1) == 0);
    // History rows are not re-wrapped, so their columns keep their offsets.
    CHECK(reflowPlacementAfterReflow(lines, 4, 4, 10, 0, -1) ==
          ReflowPlacement::Verbatim);
}

void testReflowFitsWithoutBreak() {
    // Old grid rows 0..3 re-wrap into the same 4 rows: a 2-row line collapses
    // to 1 row and the last line grows to 2. The stream positions are
    // prefix sums of the new heights.
    const std::vector<ReflowLine> lines = {
        ReflowLine{0, 2, 1}, ReflowLine{2, 1, 1}, ReflowLine{3, 1, 2}};
    // Mark on the first row of the collapsing line: stays at the line start.
    CHECK(remapMarkAfterReflow(lines, 4, 4, 10, 10, -1) == 10);
    // Mark on the line's continuation row: clamps to the shrunken line.
    CHECK(remapMarkAfterReflow(lines, 4, 4, 10, 11, -1) == 10);
    CHECK(remapMarkAfterReflow(lines, 4, 4, 10, 12, -1) == 11);
    CHECK(remapMarkAfterReflow(lines, 4, 4, 10, 13, -1) == 12);
    // Nothing is pushed to scrollback, so every row is re-wrapped.
    CHECK(reflowPlacementAfterReflow(lines, 4, 4, 10, 10, -1) ==
          ReflowPlacement::Placed);
    CHECK(reflowPlacementAfterReflow(lines, 4, 4, 10, 13, -1) ==
          ReflowPlacement::Placed);
}

void testReflowBackfillKeepsRows() {
    // Widening shrinks the grid content to 2 rows inside a 4-row grid; two
    // history lines pop back and sit above it. The rows above the marks
    // change, their absolute rows do not.
    const std::vector<ReflowLine> lines = {ReflowLine{0, 1, 1},
                                           ReflowLine{1, 1, 1}};
    CHECK(remapMarkAfterReflow(lines, 2, 4, 5, 5, -1) == 5);
    CHECK(remapMarkAfterReflow(lines, 2, 4, 5, 6, -1) == 6);
}

void testReflowBreakPreservesVerbatimZone() {
    // The grid overflows: libvterm gives up at a line and pushes everything
    // from the top through that line's start to scrollback verbatim. Marks in
    // that zone keep their rows; marks below remap into the re-wrapped stream.
    // Lines: a 2-row line that would need 3 rows, then two 1-row lines.
    const std::vector<ReflowLine> lines = {
        ReflowLine{0, 2, 3}, ReflowLine{2, 1, 1}, ReflowLine{3, 1, 1}};

    // Row 0 is the breaking line's head: pushed verbatim, row preserved.
    CHECK(remapMarkAfterReflow(lines, 4, 3, 7, 7, -1) == 7);
    CHECK(reflowPlacementAfterReflow(lines, 4, 3, 7, 7, -1) ==
          ReflowPlacement::Verbatim);
    // Row 1 is the breaking line's continuation row: libvterm drops that row,
    // the mark clamps to the line head.
    CHECK(remapMarkAfterReflow(lines, 4, 3, 7, 8, -1) == 7);
    CHECK(reflowPlacementAfterReflow(lines, 4, 3, 7, 8, -1) ==
          ReflowPlacement::Dropped);
    // Rows below the break map into the placed stream after the verbatim row.
    CHECK(remapMarkAfterReflow(lines, 4, 3, 7, 9, -1) == 8);
    CHECK(reflowPlacementAfterReflow(lines, 4, 3, 7, 9, -1) ==
          ReflowPlacement::Placed);
    CHECK(remapMarkAfterReflow(lines, 4, 3, 7, 10, -1) == 9);
    // History rows are untouched by the whole affair.
    CHECK(remapMarkAfterReflow(lines, 4, 3, 7, 2, -1) == 2);
}

void testReflowBlankRowsAbsorbOverflow() {
    // Trailing blank rows let content shift down instead of spilling: a 2-row
    // line plus three blank rows shrink from a 5-row to a 4-row grid without a
    // break. The stream order is unchanged, so rows map by prefix sums.
    const std::vector<ReflowLine> lines = {
        ReflowLine{0, 2, 2, false}, ReflowLine{2, 1, 1, true},
        ReflowLine{3, 1, 1, true},  ReflowLine{4, 1, 1, true}};
    CHECK(remapMarkAfterReflow(lines, 5, 4, 6, 6, -1) == 6);
    CHECK(remapMarkAfterReflow(lines, 5, 4, 6, 7, -1) == 7);
    CHECK(remapMarkAfterReflow(lines, 5, 4, 6, 8, -1) == 8);
    CHECK(remapMarkAfterReflow(lines, 5, 4, 6, 9, -1) == 9);
    CHECK(remapMarkAfterReflow(lines, 5, 4, 6, 10, -1) == 10);
}

void testReflowCursorBlocksShiftDown() {
    // libvterm only shifts content down into trailing blank rows while the
    // cursor cell has not been copied yet. The same geometry therefore takes
    // different paths depending on where the cursor sits.
    // Lines: a 2-row line, then two blank rows; 4-row grid shrinks to 3.
    const std::vector<ReflowLine> lines = {
        ReflowLine{0, 2, 2}, ReflowLine{2, 1, 1, true},
        ReflowLine{3, 1, 1, true}};

    // Cursor unplaced (-1): the shift is allowed, nothing breaks, and rows
    // map by prefix sums of the new heights.
    CHECK(remapMarkAfterReflow(lines, 4, 3, 5, 5, -1) == 5);
    CHECK(remapMarkAfterReflow(lines, 4, 3, 5, 6, -1) == 6);
    CHECK(remapMarkAfterReflow(lines, 4, 3, 5, 7, -1) == 7);
    CHECK(remapMarkAfterReflow(lines, 4, 3, 5, 8, -1) == 8);

    // Cursor on the bottom row: placed before the 2-row line is reached, so
    // the shift is refused and the break happens at that line. Rows 0 (the
    // head) survives verbatim, its continuation row clamps to the head, and
    // the lines below map into the placed stream after the verbatim row.
    CHECK(remapMarkAfterReflow(lines, 4, 3, 5, 5, 3) == 5);
    CHECK(remapMarkAfterReflow(lines, 4, 3, 5, 6, 3) == 5);
    CHECK(remapMarkAfterReflow(lines, 4, 3, 5, 7, 3) == 6);
    CHECK(remapMarkAfterReflow(lines, 4, 3, 5, 8, 3) == 7);
}

void testReflowDegenerate() {
    // No logical lines (empty grid): the mark cannot move meaningfully.
    const std::vector<ReflowLine> none;
    CHECK(remapMarkAfterReflow(none, 0, 4, 0, 0, -1) == 0);

    // A mark beyond the old grid clamps to the last grid row instead of
    // walking off the end.
    const std::vector<ReflowLine> lines = {ReflowLine{0, 1, 1}};
    CHECK(remapMarkAfterReflow(lines, 1, 2, 3, 99, -1) == 3);
}

}  // namespace

int main() {
    testEvictionEmpty();
    testEvictionDropsAndShifts();
    testReflowHistoryRowsNeverMove();
    testReflowFitsWithoutBreak();
    testReflowBackfillKeepsRows();
    testReflowBreakPreservesVerbatimZone();
    testReflowBlankRowsAbsorbOverflow();
    testReflowCursorBlocksShiftDown();
    testReflowDegenerate();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all command-mark tests passed\n");
    return EXIT_SUCCESS;
}
