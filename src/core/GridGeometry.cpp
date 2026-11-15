#include "core/GridGeometry.h"

#include <algorithm>
#include <cmath>

namespace pt {

GridGeometry GridGeometry::compute(int windowW, int windowH, int cellW,
                                   int cellH, int padding, int tabBarHeight) {
    GridGeometry g;
    g.cellW = std::max(1, cellW);
    g.cellH = std::max(1, cellH);
    g.padding = std::max(0, padding);
    g.tabBarHeight = std::max(0, tabBarHeight);
    g.cols = std::max(2, (windowW - 2 * g.padding) / g.cellW);
    g.rows =
        std::max(2, (windowH - 2 * g.padding - g.tabBarHeight) / g.cellH);
    g.originX = g.padding;
    g.originY = g.padding + g.tabBarHeight;
    return g;
}

GridGeometry GridGeometry::forPane(int originX, int originY, int cellW,
                                   int cellH, int cols, int rows) {
    GridGeometry g;
    g.cellW = std::max(1, cellW);
    g.cellH = std::max(1, cellH);
    g.cols = std::max(0, cols);
    g.rows = std::max(0, rows);
    g.originX = originX;
    g.originY = originY;
    return g;
}

WindowSize GridGeometry::windowSizeForCells(int cellW, int cellH, int padding,
                                            int tabBarHeight, int minCols,
                                            int minRows) {
    const int cw = std::max(1, cellW);
    const int ch = std::max(1, cellH);
    const int pad = std::max(0, padding);
    const int bar = std::max(0, tabBarHeight);
    const int cols = std::max(1, minCols);
    const int rows = std::max(1, minRows);
    return WindowSize{cols * cw + 2 * pad, rows * ch + 2 * pad + bar};
}

int GridGeometry::contentWidth() const {
    return std::max(1, cols * cellW + 2 * padding);
}

int GridGeometry::contentHeight() const {
    return std::max(1, rows * cellH + 2 * padding + tabBarHeight);
}

int GridGeometry::gridLeft() const { return originX; }

int GridGeometry::gridTop() const { return originY; }

int GridGeometry::cellX(float windowX) const {
    const int x = static_cast<int>(std::floor(windowX - originX)) / cellW;
    return std::clamp(x, 0, std::max(0, cols - 1));
}

int GridGeometry::cellY(float windowY) const {
    const int y = static_cast<int>(std::floor(windowY - originY)) / cellH;
    return std::clamp(y, 0, std::max(0, rows - 1));
}

Rect GridGeometry::cellRect(int col, int row) const {
    return Rect{originX + col * cellW, originY + row * cellH, cellW, cellH};
}

Rect GridGeometry::searchBarRect(int widthCells) const {
    const int maxCells = std::max(1, cols - 2);
    const int wCells = std::clamp(widthCells, 1, maxCells);
    const int w = wCells * cellW;
    // One cell in from the right edge so the panel never touches the window
    // border; 4 px below the grid top keeps it inside the first row while
    // clearing the tab strip's 1 px rule.
    const int x = originX + std::max(0, cols - 1 - wCells) * cellW;
    const int y = originY + 4;
    const int h = cellH + 8;
    return Rect{x, y, w, h};
}

Rect GridGeometry::scrollbarRect(int widthPx) const {
    if (widthPx <= 0 || cellW <= 0 || cellH <= 0 || cols <= 0 || rows <= 0) {
        return Rect{};
    }
    const int gridW = cols * cellW;
    const int gridH = rows * cellH;
    // A bar as wide as the grid (or an empty one) is degenerate: the caller
    // would paint over every column instead of a slim edge overlay.
    if (gridH <= 0 || widthPx >= gridW) return Rect{};
    const int right = originX + gridW;
    // Keep the bar right of the search panel's reserved one-cell inset. On a
    // cell narrower than the nominal track the bar narrows instead of
    // covering the panel.
    const int minX = originX + (cols - 1) * cellW;
    const int x = std::max(right - widthPx, minX);
    return Rect{x, originY, right - x, gridH};
}

Rect GridGeometry::railRect(int widthPx) const {
    const Rect bar = scrollbarRect(widthPx);
    if (bar.w <= 0) return Rect{};
    // Own column, 2 px of separation from the scrollbar: the rail is chrome
    // the user aims at, not a decoration painted onto the bar.
    const int x = bar.x - widthPx - 2;
    if (x < originX) return Rect{};
    return Rect{x, bar.y, widthPx, bar.h};
}

}  // namespace pt
