// Where the terminal grid sits inside the window.
//
// Pure arithmetic: no SDL, no renderer, no config. App computes one geometry
// per resize and Renderer consumes gridTop(), so both agree on the cell origin
// instead of each re-deriving it from padding and the tab bar height.
#pragma once

#include "core/Types.h"

namespace pt {

struct GridGeometry {
    int cellW = 1;
    int cellH = 1;
    int padding = 0;
    int tabBarHeight = 0;
    int cols = 2;
    int rows = 2;

    // Clamps the metrics to usable values and fits as many whole cells as the
    // window holds, with a 2x2 floor so the grid is never empty.
    static GridGeometry compute(int windowW, int windowH, int cellW, int cellH,
                                int padding, int tabBarHeight);

    // Size the window needs to show the whole grid, padding and bar included.
    int contentWidth() const;
    int contentHeight() const;

    // Y of the first row: below the padding and the tab bar.
    int gridTop() const;

    // Window point -> cell, clamped to the grid. Floor semantics keep a point
    // anywhere inside a cell on that cell.
    int cellX(float windowX) const;
    int cellY(float windowY) const;

    // Top-left corner and size of a cell in window points. The caller is
    // responsible for clamping col/row.
    Rect cellRect(int col, int row) const;
};

}  // namespace pt
