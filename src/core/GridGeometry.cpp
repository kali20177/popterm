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
    return g;
}

int GridGeometry::contentWidth() const {
    return std::max(1, cols * cellW + 2 * padding);
}

int GridGeometry::contentHeight() const {
    return std::max(1, rows * cellH + 2 * padding + tabBarHeight);
}

int GridGeometry::gridTop() const { return padding + tabBarHeight; }

int GridGeometry::cellX(float windowX) const {
    const int x = static_cast<int>(std::floor(windowX - padding)) / cellW;
    return std::clamp(x, 0, std::max(0, cols - 1));
}

int GridGeometry::cellY(float windowY) const {
    const int y =
        static_cast<int>(std::floor(windowY - padding - tabBarHeight)) /
        cellH;
    return std::clamp(y, 0, std::max(0, rows - 1));
}

Rect GridGeometry::cellRect(int col, int row) const {
    return Rect{padding + col * cellW, gridTop() + row * cellH, cellW, cellH};
}

}  // namespace pt
