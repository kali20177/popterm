// Absolute-row selection model shared by the app, the router and their tests.
//
// Rows use the same space as search matches and command marks: 0 is the oldest
// scrollback line and historyLines()..historyLines()+rows()-1 are the live
// grid. Columns are inclusive cell columns. Keeping the selection in this
// space means scrolling the viewport never moves it: only the absolute-row
// rendering conversion changes.
#pragma once

#include <algorithm>
#include <optional>

#include "core/Types.h"

namespace pt {

// One inclusive cell position in absolute-row space.
struct SelectionPoint {
    int row = 0;
    int col = 0;
};

// Where a drag pointer is relative to the grid it started in. Above/below
// mean "outside the vertical extent", not a cell inside it.
enum class GridRegion {
    Inside,
    Above,
    Below,
};

struct Selection {
    bool active = false;
    // Pane that owns the selection. A drag keeps extending this pane even when
    // the pointer crosses a divider into a neighbour.
    int paneId = 0;
    // anchor is the fixed end; end is the moving end (the cursor or pointer).
    SelectionPoint anchor;
    SelectionPoint end;
    // Click count of the press that created the selection. A word or logical
    // line hit may legitimately cover one cell, while a plain one-cell drag
    // selects nothing.
    int clicks = 1;
};

// Normalised inclusive range (start at or before end).
struct SelectionRange {
    int startRow = 0;
    int startCol = 0;
    int endRow = 0;
    int endCol = 0;

    // True for an inverted range or for a single cell: an inclusive range of
    // one cell has no text to copy. The painter may still show that cell; a
    // multi-click word/line hit uses Selection::clicks instead.
    bool empty() const {
        return startRow > endRow ||
               (startRow == endRow && startCol >= endCol);
    }
};

SelectionRange normalizedSelection(const Selection& selection);

// True when there is something worth copying or painting: a non-empty range,
// or a one-cell word/line hit made by a multi-click press.
bool selectionHasContent(const Selection& selection);

// Moves the moving end, clamped into the given absolute row range and column
// count. Returns false for an empty grid.
bool moveSelectionEnd(Selection& selection, int row, int col, int firstRow,
                      int lastRow, int cols);

// What happened to a selection when scrollback rows were evicted from the
// front of history.
enum class SelectionEviction {
    Unchanged,  // no active selection, or nothing was evicted
    Shifted,    // every selected row survived; absolute rows moved up
    Clamped,    // clampSelection cut the selection to the surviving grid
    Cleared,    // any selected row was evicted, or the selection is gone
};

// Applies `evictedRows` front evictions. If any selected row was evicted the
// selection is cleared; otherwise every row shifts up by that amount. A
// partially evicted selection is never clamped to a tail the user did not
// select.
SelectionEviction evictSelection(Selection& selection, int evictedRows);

// Clamps an existing selection into [firstRow, lastRow] x [0, cols-1]. Used
// after eviction and as a guard against a changed grid. Clears the selection
// when no row of it survives.
SelectionEviction clampSelection(Selection& selection, int firstRow,
                                 int lastRow, int cols);

// Absolute row <-> display row for the current viewport. Display row 0 is the
// top visible row; both conversions are plain offsets and do not clamp.
inline int selectionDisplayRow(int absoluteRow, int historyLines,
                               int scrollOffset) {
    return absoluteRow - (historyLines - scrollOffset);
}

inline int selectionAbsoluteRow(int displayRow, int historyLines,
                                int scrollOffset) {
    return displayRow + (historyLines - scrollOffset);
}

// Clips an active selection to the visible absolute rows and translates it to
// display coordinates for the painter. A range cut at the top/bottom spans the
// full row on the cut edge. Returns nullopt when no visible row is covered.
std::optional<SelRange> selectionToDisplay(const Selection& selection,
                                           int firstAbsoluteRow, int rowCount,
                                           int cols);

// One autoscroll tick moves one line: positive scrolls up toward history,
// negative down toward the live screen, 0 inside the grid.
constexpr int selectionScrollStep(GridRegion region) {
    switch (region) {
        case GridRegion::Above:
            return 1;
        case GridRegion::Below:
            return -1;
        case GridRegion::Inside:
            return 0;
    }
    return 0;
}

// The alternate screen has no scrollback view, so a drag outside its grid
// must not start the timer at all.
constexpr bool selectionAutoscrollActive(GridRegion region, bool altScreen) {
    return region != GridRegion::Inside && !altScreen;
}

}  // namespace pt
