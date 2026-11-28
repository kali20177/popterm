#include "core/Selection.h"

namespace pt {

SelectionRange normalizedSelection(const Selection& selection) {
    SelectionRange range;
    range.startRow = selection.anchor.row;
    range.startCol = selection.anchor.col;
    range.endRow = selection.end.row;
    range.endCol = selection.end.col;
    if (range.endRow < range.startRow ||
        (range.endRow == range.startRow && range.endCol < range.startCol)) {
        std::swap(range.startRow, range.endRow);
        std::swap(range.startCol, range.endCol);
    }
    return range;
}

bool selectionHasContent(const Selection& selection) {
    if (!selection.active) return false;
    return !normalizedSelection(selection).empty() || selection.clicks >= 2;
}

bool moveSelectionEnd(Selection& selection, int row, int col, int firstRow,
                      int lastRow, int cols) {
    if (lastRow < firstRow || cols <= 0) return false;
    selection.end.row = std::clamp(row, firstRow, lastRow);
    selection.end.col = std::clamp(col, 0, cols - 1);
    return true;
}

SelectionEviction evictSelection(Selection& selection, int evictedRows) {
    if (!selection.active || evictedRows <= 0) {
        return SelectionEviction::Unchanged;
    }

    // The row space is 0-based, so evicting rows [0, evictedRows) removes
    // everything at or before that index. A range whose last row is gone has
    // no surviving text; clamping it to row 0 would resurrect an empty range.
    const SelectionRange before = normalizedSelection(selection);
    if (before.endRow < evictedRows) {
        selection = Selection{};
        return SelectionEviction::Cleared;
    }

    bool clamped = false;
    const auto shift = [&](SelectionPoint& point) {
        point.row -= evictedRows;
        if (point.row < 0) {
            point = SelectionPoint{};
            clamped = true;
        }
    };
    shift(selection.anchor);
    shift(selection.end);
    return clamped ? SelectionEviction::Clamped : SelectionEviction::Shifted;
}

SelectionEviction clampSelection(Selection& selection, int firstRow,
                                 int lastRow, int cols) {
    if (!selection.active) return SelectionEviction::Unchanged;
    if (lastRow < firstRow || cols <= 0) {
        selection = Selection{};
        return SelectionEviction::Cleared;
    }

    const SelectionRange before = normalizedSelection(selection);
    if (before.endRow < firstRow || before.startRow > lastRow) {
        selection = Selection{};
        return SelectionEviction::Cleared;
    }

    // Normalise first so both orientations clamp the same way, then restore
    // the anchor/end orientation.
    const bool swapped =
        selection.end.row < selection.anchor.row ||
        (selection.end.row == selection.anchor.row &&
         selection.end.col < selection.anchor.col);
    SelectionPoint start{selection.anchor.row, selection.anchor.col};
    SelectionPoint end{selection.end.row, selection.end.col};
    if (swapped) std::swap(start, end);

    if (start.row < firstRow) start = SelectionPoint{firstRow, 0};
    if (end.row > lastRow) end = SelectionPoint{lastRow, cols - 1};
    start.row = std::clamp(start.row, firstRow, lastRow);
    end.row = std::clamp(end.row, firstRow, lastRow);
    start.col = std::clamp(start.col, 0, cols - 1);
    end.col = std::clamp(end.col, 0, cols - 1);

    if (swapped) {
        selection.anchor = end;
        selection.end = start;
    } else {
        selection.anchor = start;
        selection.end = end;
    }

    const SelectionRange after = normalizedSelection(selection);
    if (before.startRow != after.startRow ||
        before.startCol != after.startCol ||
        before.endRow != after.endRow || before.endCol != after.endCol) {
        return SelectionEviction::Clamped;
    }
    return SelectionEviction::Unchanged;
}

std::optional<SelRange> selectionToDisplay(const Selection& selection,
                                           int firstAbsoluteRow, int rowCount,
                                           int cols) {
    if (!selection.active || rowCount <= 0 || cols <= 0) return std::nullopt;

    const SelectionRange range = normalizedSelection(selection);
    const int lastVisible = firstAbsoluteRow + rowCount - 1;
    if (range.endRow < firstAbsoluteRow || range.startRow > lastVisible) {
        return std::nullopt;
    }

    const int top = std::max(range.startRow, firstAbsoluteRow);
    const int bottom = std::min(range.endRow, lastVisible);
    if (top > bottom) return std::nullopt;

    SelRange display;
    display.startY = top - firstAbsoluteRow;
    display.endY = bottom - firstAbsoluteRow;
    display.startX = range.startRow < firstAbsoluteRow
                         ? 0
                         : std::clamp(range.startCol, 0, cols - 1);
    display.endX = range.endRow > lastVisible
                       ? cols - 1
                       : std::clamp(range.endCol, 0, cols - 1);
    if (display.startY == display.endY && display.startX > display.endX) {
        return std::nullopt;
    }
    return display;
}

}  // namespace pt
