// Geometry for the thin tab strip above the terminal grid.
//
// The strip is pure layout: the app decides which tab is active and hovered,
// the painters only paint the rectangles produced here. It lives in core/ (not
// ui/) so render/ never has to depend on the UI shell; keeping the maths
// separate makes it testable without SDL or a window.
#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "core/Types.h"

namespace pt {

struct TabInfo {
    int id = 0;
    std::string title;
    bool active = false;
};

struct TabBarItem {
    int id = 0;
    std::string title;
    Rect rect;       // whole tab, including the close button area
    Rect textRect;   // label area; always ends before the close reserve
    Rect closeRect;  // hit area for the close cross; zero-sized if too narrow
    bool active = false;
    bool hovered = false;
    bool closeHovered = false;
    // Draw the cross. Layout reserves closeRect whenever the tab is wide
    // enough, even for inactive tabs (so hovering does not shift the label).
    bool showClose = false;
};

struct TabBarOverlay {
    int height = 0;  // 0 = no tab bar
    std::vector<TabBarItem> items;
    Rect plusRect;
    Rect gearRect;
    bool plusHovered = false;
    bool gearHovered = false;
    // Horizontal scrolling for the tab row. The viewport is the part of the
    // strip the tabs may occupy; the gear and plus stay fixed outside it.
    // Item rects are in window coordinates and may extend past either edge
    // when the row does not fit: painters and hit-testing clip to
    // [viewLeft, viewRight). With scrollOffset 0 and everything fitting, the
    // rects are exactly the unscrolled layout.
    int viewLeft = 0;
    int viewRight = 0;
    // Total width of the tab row in content coordinates, and the offset of
    // the viewport into it. The offset is always clamped to
    // [0, max(0, contentWidth - viewportWidth)].
    int contentWidth = 0;
    int scrollOffset = 0;
};

enum class TabBarHit { None, Gear, Plus, Tab, Close };

struct TabBarHitResult {
    TabBarHit kind = TabBarHit::None;
    int tabId = 0;
};

// Auto height when [tabs] height = 0.
constexpr int kTabBarMinHeight = 28;
// A configured height below this cannot hold the icons and the close cross;
// the app promotes it so the strip stays usable.
constexpr int kTabBarEffectiveMinHeight = 20;
constexpr int kTabBarTabMinWidth = 70;
constexpr int kTabBarTabMaxWidth = 220;

// Logical width of `utf8` using the terminal's cell metrics.
int tabTextWidth(const std::string& utf8, int cellWidth);

// Byte offset of the longest prefix that fits `maxWidth`; the caller appends
// an ellipsis when the returned offset is less than utf8.size().
size_t tabTextFit(const std::string& utf8, int cellWidth, int maxWidth);

int tabBarHeightFor(int cellHeight, int configuredHeight);

// windowW is the logical width of the window. Hover arguments are ids (0 =
// none) so the caller can drive hover state from the mouse. scrollOffset is
// the horizontal offset into the tab row; it is clamped, so a stale value
// after a resize or a tab close cannot expose empty space. Tabs never shrink
// below kTabBarTabMinWidth while the viewport can hold one: a row that does
// not fit keeps its preferred widths and scrolls instead.
TabBarOverlay layoutTabBar(int windowW, int barHeight, int cellWidth,
                           int cellHeight, const std::vector<TabInfo>& tabs,
                           int hoveredTabId, int hoveredCloseId,
                           bool hoveredPlus, bool hoveredGear,
                           int scrollOffset = 0);

// Same layout, written into a caller-owned overlay. `items` keeps its vector
// capacity and per-item title buffers across calls so an animation frame
// rebuilds the strip without reallocating containers.
void layoutTabBarInto(TabBarOverlay& out, int windowW, int barHeight,
                      int cellWidth, int cellHeight,
                      const std::vector<TabInfo>& tabs, int hoveredTabId,
                      int hoveredCloseId, bool hoveredPlus, bool hoveredGear,
                      int scrollOffset = 0);

// Scroll offset that brings `tabId` fully into the viewport with the least
// movement from `currentScroll` (left when the tab is left of the view, right
// when it is right of it). Returns the clamped currentScroll when the id is
// unknown or the tab is already visible. Callers keep the offset; this helper
// only computes it.
int tabBarScrollToTab(const TabBarOverlay& bar, int tabId, int currentScroll);

// Moves the element at `source` so it ends up at index `target`, keeping the
// relative order of everything else. Equivalent to "take the tab out of the
// row and insert it at the drop slot". Returns false and leaves the vector
// untouched when either index is out of range or both are the same, so a drop
// on the tab's own position is not a change.
template <typename T>
bool moveItem(std::vector<T>& items, std::size_t source, std::size_t target) {
    if (source >= items.size() || target >= items.size() || source == target) {
        return false;
    }
    if (source < target) {
        std::rotate(items.begin() + static_cast<std::ptrdiff_t>(source),
                    items.begin() + static_cast<std::ptrdiff_t>(source + 1),
                    items.begin() + static_cast<std::ptrdiff_t>(target + 1));
    } else {
        std::rotate(items.begin() + static_cast<std::ptrdiff_t>(target),
                    items.begin() + static_cast<std::ptrdiff_t>(source),
                    items.begin() + static_cast<std::ptrdiff_t>(source + 1));
    }
    return true;
}

TabBarHitResult hitTestTabBar(const TabBarOverlay& bar, float x, float y);

}  // namespace pt
