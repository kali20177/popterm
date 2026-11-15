// Where the terminal grid sits inside the window.
//
// Pure arithmetic: no SDL, no renderer, no config. App computes one geometry
// per resize and Renderer consumes gridTop(), so both agree on the cell origin
// instead of each re-deriving it from padding and the tab bar height.
#pragma once

#include "core/Types.h"

namespace pt {

// Pixel size of a window showing a whole number of cells, padding and tab bar
// included.
struct WindowSize {
    int w = 1;
    int h = 1;
};

struct GridGeometry {
    int cellW = 1;
    int cellH = 1;
    int padding = 0;
    int tabBarHeight = 0;
    int cols = 2;
    int rows = 2;
    // Top-left of the grid in window points. compute() sets these from
    // padding and the tab bar; forPane() sets them to a split pane's rect, so
    // every geometry method below works in window coordinates for both the
    // whole-window grid and one pane.
    int originX = 0;
    int originY = 0;

    // Clamps the metrics to usable values and fits as many whole cells as the
    // window holds, with a 2x2 floor so the grid is never empty.
    static GridGeometry compute(int windowW, int windowH, int cellW, int cellH,
                                int padding, int tabBarHeight);

    // One pane's grid: an exact whole-cell rect (cols*cellW by rows*cellH)
    // whose origin is already in window coordinates. padding/tabBarHeight are
    // zero because the pane rect has absorbed them.
    static GridGeometry forPane(int originX, int originY, int cellW, int cellH,
                                int cols, int rows);

    // Smallest window that still shows minCols x minRows whole cells, padding
    // and tab bar included. Used for the window's resize minimum.
    static WindowSize windowSizeForCells(int cellW, int cellH, int padding,
                                         int tabBarHeight, int minCols,
                                         int minRows);

    // Size the window needs to show the whole grid, padding and bar included.
    int contentWidth() const;
    int contentHeight() const;

    // Left/top of the first cell in window points.
    int gridLeft() const;
    int gridTop() const;

    // Window point -> cell, clamped to the grid. Floor semantics keep a point
    // anywhere inside a cell on that cell.
    int cellX(float windowX) const;
    int cellY(float windowY) const;

    // Top-left corner and size of a cell in window points. The caller is
    // responsible for clamping col/row.
    Rect cellRect(int col, int row) const;

    // Panel rect for the in-grid search bar: `widthCells` cells wide (clamped
    // to the grid, leaving one cell at the right edge) and one cell tall plus
    // vertical padding. It starts just below the grid top, so it can never
    // overlap the tab strip.
    Rect searchBarRect(int widthCells) const;

    // Overlay scrollbar track: up to `widthPx` wide on the right edge of the
    // grid cells, spanning the full grid height. It overlays the rightmost
    // column (the search panel already reserves one cell at the right edge,
    // so the two stay side by side; a cell narrower than the requested width
    // narrows the bar instead of covering the panel). Empty when the metrics
    // are degenerate or the bar would cover the whole grid.
    Rect scrollbarRect(int widthPx = 8) const;

    // Dedicated marker-rail lane: up to `widthPx` wide, immediately left of
    // the scrollbar with a small gap -- two separate columns, the way the
    // reference harnesses draw them. Overlay like the bar (compute() takes
    // no rail input, so appearing or disappearing never changes the column
    // count). Empty when the bar is degenerate or the grid is too narrow to
    // fit both lanes. The rail's own width constant lives in core/Rail.h;
    // callers pass it so this geometry stays a plain rect function.
    Rect railRect(int widthPx) const;

};

}  // namespace pt
