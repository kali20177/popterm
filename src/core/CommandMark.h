// OSC 133 command marks: the semantic layer of the marker rail.
//
// The terminal engine passively listens for the shell-integration sequences
// A (prompt start), B (prompt end), C (command start) and D (command done,
// with exit code) and records one mark per event. Every mark anchors to an
// absolute row -- the same coordinate space as ScreenView::search() results:
// row 0 is the oldest scrollback line and historyLines()..historyLines() +
// rows() - 1 are the live grid rows. The display layer (marker rail, hover
// preview) treats PromptStart as the command's anchor.
//
// This header holds the value types plus the two pieces of anchoring math
// that must survive every path which shifts the row space: history eviction
// and resize reflow. They are pure integer functions with no SDL and no
// engine dependency, so the engine and the headless tests agree on one
// definition.
#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace pt {

// Which OSC 133 event a mark records.
enum class MarkEvent : uint8_t {
    PromptStart,   // 133;A
    PromptEnd,     // 133;B
    CommandStart,  // 133;C
    CommandDone,   // 133;D[;exit]
};

// One command boundary. `exitCode` is meaningful for CommandDone marks and 0
// for the others. `col` is the cursor column at record time; the hover
// preview reads it on PromptEnd (the typed input starts where the prompt
// ended) and CommandStart (where the input ends when C arrives before the
// echoed Enter). The other events only carry it for uniformity.
struct CommandMark {
    int row = 0;
    MarkEvent event = MarkEvent::PromptStart;
    int exitCode = 0;
    int col = 0;
};

// Returns the marks that survive the eviction of the oldest `evictedLines`
// history lines, re-anchored to the new row space: marks anchored inside the
// evicted prefix are dropped (their content is gone), the rest shift down.
// Relative order is preserved.
std::vector<CommandMark> marksAfterEviction(std::span<const CommandMark> marks,
                                            int evictedLines);

// One logical line of the live grid, captured just before a resize. Rows are
// the grid's own rows (0 = top). `oldHeight` is the rows the line occupied at
// the old width; `newHeight` the rows the same content occupies at the new
// width (never 0). `blank` lines carry no content at all, which matters
// because a run of blank rows absorbs overflow instead of spilling.
struct ReflowLine {
    int startRow = 0;
    int oldHeight = 0;
    int newHeight = 0;
    bool blank = false;
};

// Maps a mark's absolute row through a resize that re-wrapped the live grid.
//
// `lines` describes the old grid's logical lines in top-down order;
// `oldGridRows`/`newGridRows` are the grid heights before/after;
// `oldHistoryLines` is historyLines() before the resize; `oldAbsoluteRow` is
// the mark's row in the pre-resize space. `cursorRow` is the cursor's old
// grid row: libvterm only lets overflowing content shift down into blank
// rows while the cursor cell has not been copied yet, and where the break
// falls depends on that, so the sim needs it (-1 simulates a cursor that is
// never placed). Returns the row in the post-resize space, before any
// history eviction that happened during the resize (the caller applies that
// shift on top).
//
// History marks never move: reflow only re-wraps the live grid and moves rows
// at the history/grid boundary, and both movements preserve every row's
// distance from the oldest history line. The caller is responsible for
// clamping the result into [0, historyLines() + rows() - 1]; the blank-line
// overflow corner can land one row past the live grid.
//
// The sim mirrors libvterm's resize_buffer() at line granularity: the cursor
// counts as placed once the line containing it has been placed. A cursor
// sitting mid-line inside a line that re-wraps can still differ from
// libvterm's cell-level tracking by one guard outcome.
int remapMarkAfterReflow(std::span<const ReflowLine> lines, int oldGridRows,
                         int newGridRows, int oldHistoryLines,
                         int oldAbsoluteRow, int cursorRow);

// How the reflow treated one absolute row. Used by range anchors (OSC 8
// hyperlinks) that need to know whether columns moved.
//   Placed:   the row sits below the break and was re-wrapped at the new
//             width; columns follow the new line layout.
//   Verbatim: the row is history, or it was pushed to scrollback unchanged;
//             its column offsets stay valid.
//   Dropped:  the row is a continuation row of the breaking line, which
//             libvterm discards; nothing on it can be mapped safely.
enum class ReflowPlacement : uint8_t { Placed, Verbatim, Dropped };

ReflowPlacement reflowPlacementAfterReflow(
    std::span<const ReflowLine> lines, int oldGridRows, int newGridRows,
    int oldHistoryLines, int oldAbsoluteRow, int cursorRow);

}  // namespace pt
