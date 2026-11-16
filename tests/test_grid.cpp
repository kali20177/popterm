// GridGeometry: pure layout arithmetic. No SDL, no renderer, no config.
#include <cstdio>
#include <cstdlib>

#include "core/GridGeometry.h"
#include "core/WindowHitTest.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,   \
                         __LINE__, #cond);                                \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

void testWindow900x420() {
    // 900x420 with 8x18 cells fits 112 whole columns and 23 whole rows.
    const GridGeometry plain = GridGeometry::compute(900, 420, 8, 18, 0, 0);
    CHECK(plain.cols == 112);
    CHECK(plain.rows == 23);
    CHECK(plain.gridTop() == 0);
    CHECK(plain.contentWidth() == 896);
    CHECK(plain.contentHeight() == 414);

    // Padding shrinks the fitting area on both sides but is added back to the
    // content size, so the window still shows the same number of pixels.
    const GridGeometry padded = GridGeometry::compute(900, 420, 8, 18, 8, 0);
    CHECK(padded.cols == 110);
    CHECK(padded.rows == 22);
    CHECK(padded.gridTop() == 8);
    CHECK(padded.contentWidth() == 896);
    CHECK(padded.contentHeight() == 412);

    // The tab bar takes height off the top and is part of the content height.
    const GridGeometry barred = GridGeometry::compute(900, 420, 8, 18, 0, 30);
    CHECK(barred.cols == 112);
    CHECK(barred.rows == 21);
    CHECK(barred.gridTop() == 30);
    CHECK(barred.contentWidth() == 896);
    CHECK(barred.contentHeight() == 408);

    const GridGeometry both = GridGeometry::compute(900, 420, 8, 18, 8, 30);
    CHECK(both.cols == 110);
    CHECK(both.rows == 20);
    CHECK(both.gridTop() == 38);
    CHECK(both.contentWidth() == 896);
    CHECK(both.contentHeight() == 406);
}

void testGutterExtras() {
    // 880 px holding 109 cells (872 px) plus an 8 px split gutter: the grid
    // reports the cells without the gutter, and the content size adds it back
    // so the window is measured at the width it actually is.
    const GridGeometry g = GridGeometry::compute(880, 420, 8, 18, 0, 0, 8, 0);
    CHECK(g.extraW == 8);
    CHECK(g.extraH == 0);
    CHECK(g.cols == 109);
    CHECK(g.rows == 23);
    CHECK(g.contentWidth() == 880);
    CHECK(g.contentHeight() == 414);

    // Negative extras clamp to zero instead of growing the cell count.
    const GridGeometry clamped =
        GridGeometry::compute(900, 420, 8, 18, 0, 0, -8, -8);
    CHECK(clamped.extraW == 0);
    CHECK(clamped.extraH == 0);
    CHECK(clamped.cols == 112);
}

void testMinimumTwoByTwo() {
    // Tiny or negative windows still get a usable 2x2 grid, never an empty one.
    const int windows[][2] = {{0, 0}, {1, 1}, {10, 10}, {15, 17}, {-50, -50}};
    for (const auto& window : windows) {
        const GridGeometry g =
            GridGeometry::compute(window[0], window[1], 8, 18, 0, 0);
        CHECK(g.cols == 2);
        CHECK(g.rows == 2);
    }

    // Padding and bar larger than the window cannot push the grid below 2x2.
    const GridGeometry squeezed =
        GridGeometry::compute(10, 10, 8, 18, 100, 50);
    CHECK(squeezed.cols == 2);
    CHECK(squeezed.rows == 2);
    CHECK(squeezed.contentWidth() == 216);   // 2 * 8 + 2 * 100
    CHECK(squeezed.contentHeight() == 286);  // 2 * 18 + 2 * 100 + 50
}

void testContentSizeAtLeastOne() {
    // Degenerate metrics are clamped instead of producing a zero-sized frame.
    const GridGeometry g = GridGeometry::compute(0, 0, 0, 0, -5, -5);
    CHECK(g.cellW == 1);
    CHECK(g.cellH == 1);
    CHECK(g.padding == 0);
    CHECK(g.tabBarHeight == 0);
    CHECK(g.cols == 2);
    CHECK(g.rows == 2);
    CHECK(g.contentWidth() == 2);
    CHECK(g.contentHeight() == 2);
    CHECK(g.contentWidth() >= 1);
    CHECK(g.contentHeight() >= 1);
}

void testCellCoordinatesClamp() {
    const GridGeometry g = GridGeometry::compute(900, 420, 8, 18, 8, 30);

    // Cell boundaries: the point at x=16 is the first pixel of column 1.
    CHECK(g.cellX(8.0f) == 0);
    CHECK(g.cellX(15.9f) == 0);
    CHECK(g.cellX(16.0f) == 1);
    CHECK(g.cellY(38.0f) == 0);
    CHECK(g.cellY(55.9f) == 0);
    CHECK(g.cellY(56.0f) == 1);

    // Before the grid: negative coordinates, padding and the tab bar strip.
    CHECK(g.cellX(-100.0f) == 0);
    CHECK(g.cellX(0.0f) == 0);
    CHECK(g.cellX(7.9f) == 0);
    CHECK(g.cellY(-100.0f) == 0);
    CHECK(g.cellY(0.0f) == 0);
    CHECK(g.cellY(37.9f) == 0);

    // Past the right/bottom edge clamps to the last cell.
    CHECK(g.cellX(900.0f) == g.cols - 1);
    CHECK(g.cellX(1.0e6f) == g.cols - 1);
    CHECK(g.cellY(420.0f) == g.rows - 1);
    CHECK(g.cellY(1.0e6f) == g.rows - 1);
}

void testCellRectRoundtrip() {
    const GridGeometry g = GridGeometry::compute(900, 420, 8, 18, 8, 30);
    const int cells[][2] = {{0, 0}, {3, 2}, {109, 19}};
    for (const auto& cell : cells) {
        const Rect r = g.cellRect(cell[0], cell[1]);
        CHECK(r.x == 8 + cell[0] * 8);
        CHECK(r.y == 38 + cell[1] * 18);
        CHECK(r.w == 8);
        CHECK(r.h == 18);
        CHECK(g.cellX(static_cast<float>(r.x)) == cell[0]);
        CHECK(g.cellY(static_cast<float>(r.y)) == cell[1]);
        CHECK(g.cellX(static_cast<float>(r.x + r.w / 2)) == cell[0]);
        CHECK(g.cellY(static_cast<float>(r.y + r.h / 2)) == cell[1]);
    }

    // Same roundtrip with 2x cell metrics (double-width font).
    const GridGeometry wide = GridGeometry::compute(900, 420, 16, 36, 8, 30);
    CHECK(wide.cols == 55);
    CHECK(wide.rows == 10);
    CHECK(wide.contentWidth() == 896);
    CHECK(wide.contentHeight() == 406);
    const int wideCells[][2] = {{0, 0}, {10, 4}, {54, 9}};
    for (const auto& cell : wideCells) {
        const Rect r = wide.cellRect(cell[0], cell[1]);
        CHECK(r.x == 8 + cell[0] * 16);
        CHECK(r.y == 38 + cell[1] * 36);
        CHECK(r.w == 16);
        CHECK(r.h == 36);
        CHECK(wide.cellX(static_cast<float>(r.x)) == cell[0]);
        CHECK(wide.cellY(static_cast<float>(r.y)) == cell[1]);
        CHECK(wide.cellX(static_cast<float>(r.x + r.w / 2)) == cell[0]);
        CHECK(wide.cellY(static_cast<float>(r.y + r.h / 2)) == cell[1]);
    }
}

void testPaneGeometry() {
    // A pane's grid starts at its own origin, not at the window padding.
    const GridGeometry pane = GridGeometry::forPane(400, 0, 8, 18, 50, 22);
    CHECK(pane.gridLeft() == 400);
    CHECK(pane.gridTop() == 0);
    CHECK(pane.cols == 50);
    CHECK(pane.rows == 22);
    CHECK(pane.cellX(400.0f) == 0);
    CHECK(pane.cellX(407.9f) == 0);
    CHECK(pane.cellX(408.0f) == 1);
    CHECK(pane.cellY(0.0f) == 0);
    CHECK(pane.cellY(17.9f) == 0);
    CHECK(pane.cellY(18.0f) == 1);
    CHECK((pane.cellRect(1, 1) == Rect{408, 18, 8, 18}));
    CHECK((pane.searchBarRect(28) == Rect{568, 4, 224, 26}));
    CHECK((pane.scrollbarRect() == Rect{792, 0, 8, 396}));
    CHECK((pane.railRect(20) == Rect{770, 0, 20, 396}));

    // A pane with a reserved right chrome lane anchors the scrollbar and
    // rail past the last text cell: the rail starts exactly where the text
    // ends and the 8 px bar ends at the pane's right edge.
    const GridGeometry lanned =
        GridGeometry::forPane(400, 0, 8, 18, 50, 22, 30);
    CHECK(lanned.rightInsetPx == 30);
    CHECK((lanned.scrollbarRect() == Rect{822, 0, 8, 396}));
    CHECK((lanned.railRect(20) == Rect{800, 0, 20, 396}));
    CHECK(lanned.railRect(20).x ==
          lanned.gridLeft() + lanned.cols * lanned.cellW);
    // A track wider than the lane narrows to the lane instead of covering
    // the text cells.
    CHECK((lanned.scrollbarRect(40) == Rect{800, 0, 30, 396}));

    // A narrow pane can be degenerate without producing negative rects.
    const GridGeometry empty = GridGeometry::forPane(10, 20, 8, 18, 0, 0);
    CHECK(empty.scrollbarRect().w == 0);
    CHECK(empty.railRect(20).w == 0);
    CHECK(empty.cellX(0.0f) == 0);
    CHECK(empty.cellY(0.0f) == 0);
}

void testScrollbarRect() {
    const GridGeometry g = GridGeometry::compute(900, 420, 8, 18, 8, 30);

    // The default 8 px track hugs the right edge of the grid cells and spans
    // the full grid height, below the tab strip.
    const Rect bar = g.scrollbarRect();
    CHECK(bar.w == 8);
    CHECK(bar.h == g.rows * g.cellH);
    CHECK(bar.y == g.gridTop());
    CHECK(bar.x == g.padding + g.cols * g.cellW - 8);
    CHECK(bar.x + bar.w == g.padding + g.cols * g.cellW);

    // A wider track stays flush with the same right edge when the cell can
    // hold it.
    const GridGeometry wideGrid =
        GridGeometry::compute(900, 420, 16, 36, 8, 30);
    const Rect wide = wideGrid.scrollbarRect(12);
    CHECK(wide.w == 12);
    CHECK(wide.x == wideGrid.padding + wideGrid.cols * wideGrid.cellW - 12);

    // A cell narrower than the nominal track narrows the bar instead of
    // covering the search panel's reserved right cell.
    const GridGeometry narrow = GridGeometry::compute(100, 100, 4, 8, 0, 0);
    const Rect slim = narrow.scrollbarRect();
    CHECK(slim.w == narrow.cellW);
    CHECK(slim.x == narrow.padding + (narrow.cols - 1) * narrow.cellW);
    CHECK(slim.x + slim.w == narrow.padding + narrow.cols * narrow.cellW);

    // Degenerate metrics and a bar that would cover the whole grid are empty.
    CHECK(g.scrollbarRect(0).w == 0);
    CHECK(g.scrollbarRect(-4).w == 0);
    CHECK(g.scrollbarRect(g.cols * g.cellW).w == 0);
    CHECK(GridGeometry{}.scrollbarRect().w == 0);
}

// A whole-cell window size: 20 columns x 3 rows with 8x18 cells, 8 px padding
// and a 30 px bar is 176 x 100, and the grid fitted at that size is the floor.
void testWindowSizeForCells() {
    const WindowSize min =
        GridGeometry::windowSizeForCells(8, 18, 8, 30, 20, 3);
    CHECK(min.w == 176);
    CHECK(min.h == 100);

    const GridGeometry g = GridGeometry::compute(min.w, min.h, 8, 18, 8, 30);
    CHECK(g.cols == 20);
    CHECK(g.rows == 3);

    // Degenerate metrics clamp to one-pixel cells and zero padding.
    const WindowSize tiny =
        GridGeometry::windowSizeForCells(0, 0, 0, 0, 1, 1);
    CHECK(tiny.w == 1);
    CHECK(tiny.h == 1);

    // No bar, no padding: exactly the cell grid.
    const WindowSize bare =
        GridGeometry::windowSizeForCells(10, 20, 0, 0, 20, 3);
    CHECK(bare.w == 200);
    CHECK(bare.h == 60);
}

// Resize bands: 5 pt edges, 12 pt corner squares winning where they overlap;
// outside points and degenerate windows are normal regions.
void testWindowHitZones() {
    const auto zone = [](int w, int h, int x, int y) {
        return windowHitZone(w, h, x, y, kResizeEdgePx, kResizeCornerPx);
    };

    CHECK(zone(900, 420, 2, 200) == WindowHitZone::Left);
    CHECK(zone(900, 420, 897, 200) == WindowHitZone::Right);
    CHECK(zone(900, 420, 450, 3) == WindowHitZone::Top);
    CHECK(zone(900, 420, 450, 417) == WindowHitZone::Bottom);
    CHECK(zone(900, 420, 2, 2) == WindowHitZone::TopLeft);
    CHECK(zone(900, 420, 897, 2) == WindowHitZone::TopRight);
    CHECK(zone(900, 420, 2, 417) == WindowHitZone::BottomLeft);
    CHECK(zone(900, 420, 897, 417) == WindowHitZone::BottomRight);

    // The corner square is wider than the edge band, but the middle of a
    // border stays a resize band only within edgePx.
    CHECK(zone(900, 420, 10, 10) == WindowHitZone::TopLeft);
    CHECK(zone(900, 420, 10, 200) == WindowHitZone::None);
    CHECK(zone(900, 420, 450, 10) == WindowHitZone::None);

    CHECK(zone(900, 420, -1, 200) == WindowHitZone::None);
    CHECK(zone(900, 420, 900, 200) == WindowHitZone::None);
    CHECK(zone(0, 0, 0, 0) == WindowHitZone::None);

    // A tiny window never lets the bands cover more than half of it.
    CHECK(zone(8, 8, 0, 0) == WindowHitZone::TopLeft);
    CHECK(zone(8, 8, 7, 7) == WindowHitZone::BottomRight);
}

}  // namespace

int main() {
    testWindow900x420();
    testGutterExtras();
    testMinimumTwoByTwo();
    testContentSizeAtLeastOne();
    testCellCoordinatesClamp();
    testCellRectRoundtrip();
    testPaneGeometry();
    testScrollbarRect();
    testWindowSizeForCells();
    testWindowHitZones();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
