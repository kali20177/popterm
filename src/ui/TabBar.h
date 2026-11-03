// Geometry for the thin tab strip above the terminal grid.
//
// The strip is pure layout: the app decides which tab is active and hovered,
// the renderer only paints the rectangles produced here. Keeping the maths
// separate makes it testable without SDL or a window.
#pragma once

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
// none) so the caller can drive hover state from the mouse.
TabBarOverlay layoutTabBar(int windowW, int barHeight, int cellWidth,
                           int cellHeight, const std::vector<TabInfo>& tabs,
                           int hoveredTabId, int hoveredCloseId,
                           bool hoveredPlus, bool hoveredGear);

TabBarHitResult hitTestTabBar(const TabBarOverlay& bar, float x, float y);

}  // namespace pt
