#include "core/GridGeometry.h"

#include <algorithm>
#include <cmath>

namespace pt {

GridGeometry GridGeometry::compute(int windowW, int windowH, int cellW,
                                   int cellH, int padding, int tabBarHeight,
                                   int extraW, int extraH) {
    GridGeometry g;
    g.cellW = std::max(1, cellW);
    g.cellH = std::max(1, cellH);
    g.padding = std::max(0, padding);
    g.tabBarHeight = std::max(0, tabBarHeight);
    g.extraW = std::max(0, extraW);
    g.extraH = std::max(0, extraH);
    g.cols = std::max(2, (windowW - 2 * g.padding - g.extraW) / g.cellW);
    g.rows = std::max(
        2, (windowH - 2 * g.padding - g.tabBarHeight - g.extraH) / g.cellH);
    g.originX = g.padding;
    g.originY = g.padding + g.tabBarHeight;
    return g;
}

GridGeometry GridGeometry::forPane(int originX, int originY, int cellW,
                                   int cellH, int cols, int rows,
                                   int rightInsetPx) {
    GridGeometry g;
    g.cellW = std::max(1, cellW);
    g.cellH = std::max(1, cellH);
    g.cols = std::max(0, cols);
    g.rows = std::max(0, rows);
    g.rightInsetPx = std::max(0, rightInsetPx);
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
    return std::max(1, cols * cellW + 2 * padding + extraW);
}

int GridGeometry::contentHeight() const {
    return std::max(1, rows * cellH + 2 * padding + tabBarHeight + extraH);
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
    if (gridH <= 0) return Rect{};
    // In a pane with a chrome lane the bar lives entirely in that lane; the
    // lane caps its width, so it can never cover a text cell.
    const int barW =
        rightInsetPx > 0 ? std::min(widthPx, rightInsetPx) : widthPx;
    // A bar as wide as the text grid (or an empty one) is degenerate: the
    // caller would paint over every column instead of a slim edge overlay.
    if (barW >= gridW) return Rect{};
    const int right = rightEdge();
    int x = right - barW;
    if (rightInsetPx == 0) {
        // Without a lane, keep the bar right of the search panel's reserved
        // one-cell inset; a narrow cell narrows the bar instead.
        x = std::max(x, originX + (cols - 1) * cellW);
    }
    return Rect{x, originY, right - x, gridH};
}

Rect GridGeometry::railRect(int widthPx) const {
    // Anchor the rail to the actual scrollbar, not to a bar as wide as the
    // rail: with a chrome lane the rail must start exactly at the text edge.
    const Rect bar = scrollbarRect(kScrollbarWidthPx);
    if (bar.w <= 0) return Rect{};
    // Own column, kRailScrollbarGapPx of separation from the scrollbar: the
    // rail is chrome the user aims at, not a decoration painted onto the bar.
    const int x = bar.x - widthPx - kRailScrollbarGapPx;
    if (x < originX) return Rect{};
    return Rect{x, bar.y, widthPx, bar.h};
}

}  // namespace pt
