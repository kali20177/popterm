// Small input decisions shared by the app shell and its tests. Keeping these
// free of SDL lets the behaviour be covered without a window.
#pragma once

#include <algorithm>

namespace pt {

// The action half of the edge trigger: false on auto-repeat so a held chord
// does not invoke settings / new tab / close / copy / paste / scroll twice.
// See bindingConsumed() for what happens to the repeat itself.
inline bool bindingAllowed(bool keyRepeat) { return !keyRepeat; }

// A matched chord is always consumed. Its action runs only on the initial
// press; a repeat must be swallowed too, otherwise holding a bound chord leaks
// its modifiers into the shell (e.g. Ctrl-Tab arrives as a control byte).
// Keys that match no binding still fall through so normal terminal repeat
// (arrows, backspace, ...) keeps working.
inline bool bindingConsumed(bool matched, bool keyRepeat) {
    (void)keyRepeat;  // repeats are consumed, just not acted upon
    return matched;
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

}  // namespace pt
