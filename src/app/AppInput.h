// Small input decisions shared by the app shell and its tests. Keeping these
// free of SDL lets the behaviour be covered without a window.
#pragma once

#include <algorithm>
#include <cstddef>
#include <span>
#include <utility>

#include "term/ScreenView.h"

namespace pt {

// The action half of the edge trigger: true only for the initial physical
// press, so a held chord does not invoke settings / new tab / close / copy /
// paste / scroll twice. InputRouter::keyDown() calls this after
// bindingConsumed() has decided the chord is swallowed; the action itself
// still runs only when this returns true.
inline bool bindingAllowed(bool keyRepeat) { return !keyRepeat; }

// The swallow half of the edge trigger: a matched chord is always consumed,
// on the initial press and on every auto-repeat alike. keyRepeat is ignored
// by design -- a repeat must not fall through to the terminal, otherwise
// holding a bound chord leaks its modifiers into the shell (e.g. Ctrl-Tab
// arrives as a control byte). Keys that match no binding are not consumed, so
// normal terminal repeat (arrows, backspace, ...) keeps working.
inline bool bindingConsumed(bool matched, bool keyRepeat) {
    (void)keyRepeat;  // press and repeat alike; only `matched` matters
    return matched;
}

// A bound chord consumes its key-down, but macOS still delivers the composed
// character as SDL_EVENT_TEXT_INPUT (Option+Shift+= -> ±). The text belongs to
// the consumed press when one is pending; the search field and an IME commit
// own their text and must never be swallowed.
inline bool textInputConsumedByBinding(bool searchOpen, bool imeCommit,
                                       std::size_t pendingPresses) {
    return !searchOpen && !imeCommit && pendingPresses > 0;
}

// The close cross is always painted for the active tab and for the hovered
// tab. A click in the reserved close area of an idle tab that was not hovered
// must activate it instead: only a cross the user could actually see closes.
inline bool tabBarClickCloses(int tabId, int hoveredCloseId, int activeTabId) {
    return tabId != 0 && (tabId == activeTabId || tabId == hoveredCloseId);
}

// Inline context-menu metrics. The width is derived from the widest label on
// every frame, so a language switch while the menu is open cannot leave the
// text overflowing the panel.
inline int contextMenuItemHeight(int cellHeight) {
    return std::max(26, cellHeight + 10);
}

inline int contextMenuWidth(int cellWidth, int widestLabelPx) {
    const int cw = std::max(1, cellWidth);
    return std::max(cw * 4, std::max(0, widestLabelPx)) + 24;
}

// A key release belongs to the search field when the field still owns the
// keyboard, or when it owned the matching press (Escape closes the field on
// the press, but its release must not reach the shell as an orphan key-up).
inline bool keyUpOwnedBySearch(bool searchOpen, bool pressConsumedBySearch) {
    return searchOpen || pressConsumedBySearch;
}

// Search matches are sorted by absolute row (then column). Returns the index
// of the match nearest to `row` / `startCol`, or -1 when the list is empty.
// Row distance dominates, a column tie treats wide matches as points; ties
// keep the earlier (topmost/leftmost) match.
inline int nearestSearchMatch(std::span<const SearchMatch> matches, int row,
                              int startCol) {
    int best = -1;
    long long bestRow = 0;
    long long bestCol = 0;
    for (std::size_t i = 0; i < matches.size(); ++i) {
        const long long dr =
            static_cast<long long>(matches[i].row) - static_cast<long long>(row);
        const long long dc = static_cast<long long>(matches[i].startCol) -
                             static_cast<long long>(startCol);
        const long long rowDistance = dr < 0 ? -dr : dr;
        const long long colDistance = dc < 0 ? -dc : dc;
        if (best < 0 || rowDistance < bestRow ||
            (rowDistance == bestRow && colDistance < bestCol)) {
            best = static_cast<int>(i);
            bestRow = rowDistance;
            bestCol = colDistance;
        }
    }
    return best;
}

// Half-open index range [begin, end) of matches whose absolute row lies in
// [firstRow, firstRow + rowCount). Matches are row-sorted, so the range is two
// binary searches even when the scrollback holds thousands of hits.
inline std::pair<std::size_t, std::size_t> visibleSearchMatchRange(
    std::span<const SearchMatch> matches, int firstRow, int rowCount) {
    if (matches.empty() || rowCount <= 0) return {0, 0};
    const auto byRow = [](const SearchMatch& match, int row) {
        return match.row < row;
    };
    const auto begin =
        std::lower_bound(matches.begin(), matches.end(), firstRow, byRow);
    const auto end = std::lower_bound(begin, matches.end(),
                                      firstRow + rowCount, byRow);
    return {static_cast<std::size_t>(begin - matches.begin()),
            static_cast<std::size_t>(end - matches.begin())};
}

}  // namespace pt
