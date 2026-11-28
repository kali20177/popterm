// Anchoring math for OSC 133 command marks: history eviction and the
// resize-reflow remap. Pure integer functions; see CommandMark.h for the
// row-space contract.
#include "core/CommandMark.h"

#include <algorithm>

namespace pt {

std::vector<CommandMark> marksAfterEviction(std::span<const CommandMark> marks,
                                            int evictedLines) {
    std::vector<CommandMark> out;
    if (marks.empty() || evictedLines <= 0) {
        if (evictedLines <= 0) out.assign(marks.begin(), marks.end());
        return out;
    }
    out.reserve(marks.size());
    for (const CommandMark& mark : marks) {
        if (mark.row < evictedLines) continue;  // content evicted with the line
        CommandMark kept = mark;
        kept.row = mark.row - evictedLines;
        out.push_back(kept);
    }
    return out;
}

namespace {

// The mark's offset inside its logical line, clamped to the line's new
// height: a prompt mark on a continuation row of a line that shrank keeps
// pointing at that line rather than drifting into the next one.
int clampOffset(int offset, int newHeight) {
    return std::clamp(offset, 0, std::max(1, newHeight) - 1);
}

// Walks libvterm's reflow placement bottom-up to find the "breaking line":
// the first logical line (from the bottom) that no longer fits the new grid
// once the already-placed content and the blank-row spare space are
// accounted for. Rows from the top through the breaking line's start are
// pushed to scrollback verbatim instead of being re-wrapped. This mirrors
// resize_buffer() in libvterm's screen.c at line granularity: the cursor
// counts as placed once its line has been placed, and from then on a
// scroll-down that would push it off the grid is refused and the content
// spills instead.
int findBreakLine(std::span<const ReflowLine> lines, int newGridRows,
                  int cursorRow) {
    int new_row = newGridRows - 1;
    // Rows [final_blank_row, newGridRows) are known blank, so content can
    // shift down into them before anything spills.
    int final_blank_row = newGridRows;
    // The cursor's row on the new grid once its cell has been copied;
    // -1 while libvterm would still report it unset.
    int placedCursorRow = -1;
    for (size_t i = lines.size(); i-- > 0;) {
        const int height = std::max(1, lines[i].newHeight);
        if (final_blank_row == new_row + 1 && lines[i].blank) {
            final_blank_row = new_row;
        }
        int new_row_start = new_row - height + 1;
        const int spare = newGridRows - final_blank_row;
        if (new_row_start < 0 && spare >= 0) {
            const int needed = -new_row_start;
            const bool shiftAllowed =
                placedCursorRow < 0 || placedCursorRow + needed < newGridRows;
            if (shiftAllowed) {
                const int downwards = std::min(needed, spare);
                new_row += downwards;
                new_row_start += downwards;
                final_blank_row += downwards;
                if (placedCursorRow >= 0) placedCursorRow += downwards;
            }
        }
        if (new_row_start < 0) return static_cast<int>(i);

        if (placedCursorRow < 0 && cursorRow >= 0 &&
            cursorRow >= lines[i].startRow &&
            cursorRow < lines[i].startRow + std::max(1, lines[i].oldHeight)) {
            placedCursorRow =
                new_row_start + clampOffset(cursorRow - lines[i].startRow,
                                            height);
        }
        new_row = new_row_start - 1;
    }
    return -1;
}

}  // namespace

int remapMarkAfterReflow(std::span<const ReflowLine> lines, int oldGridRows,
                         int newGridRows, int oldHistoryLines,
                         int oldAbsoluteRow, int cursorRow) {
    if (oldAbsoluteRow < oldHistoryLines) return oldAbsoluteRow;
    if (lines.empty() || oldGridRows <= 0 || newGridRows <= 0) {
        return oldAbsoluteRow;
    }

    const int row = std::clamp(oldAbsoluteRow - oldHistoryLines, 0,
                               oldGridRows - 1);

    // The line containing the mark. Lines tile the old grid contiguously.
    size_t index = lines.size() - 1;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (row < lines[i].startRow + std::max(1, lines[i].oldHeight)) {
            index = i;
            break;
        }
    }

    const int breakLine = findBreakLine(lines, newGridRows, cursorRow);
    // Verbatim zone: rows the reflow pushed back to scrollback unchanged.
    // The breaking line's own continuation rows are dropped by libvterm, so a
    // mark on them clamps to the line head -- the only row that survives.
    if (breakLine >= 0 &&
        row <= lines[static_cast<size_t>(breakLine)].startRow +
                   std::max(1, lines[static_cast<size_t>(breakLine)]
                                       .oldHeight) -
                   1) {
        return oldHistoryLines +
               std::min(row, lines[static_cast<size_t>(breakLine)].startRow);
    }

    // The placed stream: every line below the break, re-wrapped, in order.
    // Its first row lands `verbatim` rows into the post-resize buffer (the
    // verbatim rows pushed above it), and backfill/exhaustion above the
    // stream cancel out in absolute coordinates.
    const size_t firstPlaced =
        breakLine >= 0 ? static_cast<size_t>(breakLine) + 1 : 0;
    const int verbatim =
        breakLine >= 0 ? lines[static_cast<size_t>(breakLine)].startRow + 1
                       : 0;
    int streamRow = 0;
    for (size_t i = firstPlaced; i < index; ++i) {
        streamRow += std::max(1, lines[i].newHeight);
    }
    streamRow += clampOffset(row - lines[index].startRow,
                             lines[index].newHeight);
    return oldHistoryLines + verbatim + streamRow;
}

ReflowPlacement reflowPlacementAfterReflow(
    std::span<const ReflowLine> lines, int oldGridRows, int newGridRows,
    int oldHistoryLines, int oldAbsoluteRow, int cursorRow) {
    if (oldAbsoluteRow < oldHistoryLines) return ReflowPlacement::Verbatim;
    if (lines.empty() || oldGridRows <= 0 || newGridRows <= 0) {
        return ReflowPlacement::Verbatim;
    }

    const int row = std::clamp(oldAbsoluteRow - oldHistoryLines, 0,
                               oldGridRows - 1);
    const int breakLine = findBreakLine(lines, newGridRows, cursorRow);
    if (breakLine >= 0) {
        const ReflowLine& line = lines[static_cast<size_t>(breakLine)];
        const int lineEnd =
            line.startRow + std::max(1, line.oldHeight) - 1;
        if (row <= line.startRow) return ReflowPlacement::Verbatim;
        if (row <= lineEnd) return ReflowPlacement::Dropped;
    }
    return ReflowPlacement::Placed;
}

}  // namespace pt
