// PaneTree: pure layout, minimum size, focus navigation, resizing and
// divider hit-testing. No SDL, no engine.
#include <cstdio>
#include <cstdlib>

#include "core/PaneTree.h"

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

PaneLayoutContext context(int w, int h, int cellW = 8, int cellH = 18) {
    return PaneLayoutContext{Rect{0, 0, w, h}, cellW, cellH, 20, 3};
}

void testLeafLayout() {
    PaneTree tree(7);
    CHECK(tree.paneCount() == 1);
    CHECK(tree.contains(7));
    CHECK(tree.firstLeaf() == 7);

    const PaneLayout layout = tree.layout(context(800, 400));
    CHECK(layout.panes.size() == 1);
    CHECK(layout.panes[0].paneId == 7);
    // 30 px of right chrome, then 96 whole cells.
    CHECK(layout.panes[0].cols == 96);
    CHECK(layout.panes[0].rows == 22);  // 400 / 18 = 22.22
    CHECK((layout.panes[0].grid == Rect{0, 0, 768, 396}));
    CHECK((layout.panes[0].rect == Rect{0, 0, 800, 400}));
    CHECK(layout.totalCols == 96);
    CHECK(layout.totalRows == 22);
    CHECK(layout.dividers.empty());
    CHECK(layout.gutterPx == kPaneGutterPx);
    CHECK(layout.chromePx == kPaneRightChromePx);

    const PaneMinSize min = tree.minSize();
    CHECK(min.cols == 20);
    CHECK(min.rows == 3);
}

void testSplitColumns() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    CHECK(tree.paneCount() == 2);
    CHECK(tree.contains(1) && tree.contains(2));

    // 800 px: 2 chrome lanes (60) + gutter (8) + 91 cells. The split costs
    // about five columns because both panes need their own lane.
    const PaneLayout layout = tree.layout(context(800, 400));
    CHECK(layout.panes.size() == 2);
    CHECK(layout.panes[0].paneId == 1);
    CHECK(layout.panes[0].cols == 46);
    CHECK((layout.panes[0].grid == Rect{0, 0, 368, 396}));
    CHECK((layout.panes[0].rect == Rect{0, 0, 398, 400}));
    CHECK(layout.panes[0].rect.w - layout.panes[0].grid.w ==
          kPaneRightChromePx);
    CHECK(layout.panes[1].paneId == 2);
    CHECK(layout.panes[1].cols == 45);
    CHECK((layout.panes[1].grid == Rect{406, 0, 360, 396}));
    CHECK((layout.panes[1].rect == Rect{406, 0, 390, 400}));

    CHECK(layout.dividers.size() == 1);
    const PaneDivider& divider = layout.dividers[0];
    CHECK(divider.axis == SplitAxis::Columns);
    CHECK((divider.band == Rect{398, 0, 8, 400}));
    CHECK((divider.rect == Rect{402, 0, 1, 400}));
    CHECK((divider.hit == divider.band));
    CHECK(divider.firstCells == 46);
    CHECK(divider.secondCells == 45);
    CHECK(divider.totalCells == 91);
    CHECK(divider.firstSpanPx == kPaneRightChromePx);

    // The focused pane's right border wraps its chrome lane, not the text.
    const PaneBorderRects border = paneBorderRects(layout.panes[0].rect);
    CHECK((border.right == Rect{398, 0, 1, 400}));
    CHECK((border.left == Rect{-1, 0, 1, 400}));
    CHECK((border.top == Rect{0, -1, 398, 1}));
    CHECK((border.bottom == Rect{0, 400, 398, 1}));

    CHECK(paneAt(layout, 100, 100) == 1);
    CHECK(paneAt(layout, 390, 100) == 1);  // chrome lane belongs to pane 1
    CHECK(paneAt(layout, 398, 100) == 0);  // the gutter belongs to no pane
    CHECK(paneAt(layout, 406, 100) == 2);
    CHECK(paneAt(layout, 796, 100) == 0);  // leftover pixels after pane 2
    CHECK(paneAt(layout, 900, 100) == 0);
    CHECK(dividerAt(layout, 398, 100) == &layout.dividers[0]);
    CHECK(dividerAt(layout, 402, 100) == &layout.dividers[0]);
    CHECK(dividerAt(layout, 405, 100) == &layout.dividers[0]);
    CHECK(dividerAt(layout, 397, 100) == nullptr);
    CHECK(dividerAt(layout, 406, 100) == nullptr);
}

void testSplitRows() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Rows, 2));

    // 400 px holds 21 rows plus the 8 px gutter; chrome only affects width.
    const PaneLayout layout = tree.layout(context(800, 400));
    CHECK(layout.panes.size() == 2);
    CHECK(layout.panes[0].rows == 11);
    CHECK((layout.panes[0].grid == Rect{0, 0, 768, 198}));
    CHECK((layout.panes[0].rect == Rect{0, 0, 800, 198}));
    CHECK(layout.panes[1].rows == 10);
    CHECK((layout.panes[1].grid == Rect{0, 206, 768, 180}));
    CHECK((layout.panes[1].rect == Rect{0, 206, 800, 180}));

    CHECK(layout.dividers.size() == 1);
    const PaneDivider& divider = layout.dividers[0];
    CHECK(divider.axis == SplitAxis::Rows);
    CHECK((divider.band == Rect{0, 198, 800, 8}));
    CHECK((divider.rect == Rect{0, 202, 800, 1}));
    CHECK((divider.hit == divider.band));
    CHECK(divider.firstCells == 11);
    CHECK(divider.secondCells == 10);
    CHECK(divider.totalCells == 21);
    CHECK(divider.firstSpanPx == 0);

    const PaneBorderRects border = paneBorderRects(layout.panes[0].rect);
    CHECK((border.bottom == Rect{0, 198, 800, 1}));
}

void testOddCells() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    // 92 cells (808 px minus two lanes and the gutter) split evenly.
    PaneLayout layout = tree.layout(context(808, 400));
    CHECK(layout.panes[0].cols == 46);
    CHECK(layout.panes[1].cols == 46);

    PaneTree rows(1);
    CHECK(rows.splitLeaf(1, SplitAxis::Rows, 2));
    // 22 rows (414 px minus the gutter): 11/11.
    layout = rows.layout(context(800, 414));
    CHECK(layout.panes[0].rows == 11);
    CHECK(layout.panes[1].rows == 11);
}

void testNestedLayout() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    CHECK(tree.splitLeaf(2, SplitAxis::Rows, 3));

    const PaneLayout layout = tree.layout(context(800, 400));
    CHECK(layout.panes.size() == 3);
    CHECK(layout.panes[0].paneId == 1);
    CHECK((layout.panes[0].rect == Rect{0, 0, 398, 400}));
    CHECK((layout.panes[0].grid == Rect{0, 0, 368, 396}));
    CHECK(layout.panes[1].paneId == 2);
    CHECK((layout.panes[1].rect == Rect{406, 0, 390, 198}));
    CHECK((layout.panes[1].grid == Rect{406, 0, 360, 198}));
    CHECK(layout.panes[2].paneId == 3);
    CHECK((layout.panes[2].rect == Rect{406, 206, 390, 180}));
    CHECK((layout.panes[2].grid == Rect{406, 206, 360, 180}));

    CHECK(layout.dividers.size() == 2);
    CHECK(layout.dividers[0].axis == SplitAxis::Columns);
    CHECK((layout.dividers[0].band == Rect{398, 0, 8, 400}));
    CHECK((layout.dividers[0].rect == Rect{402, 0, 1, 400}));
    CHECK(layout.dividers[1].axis == SplitAxis::Rows);
    CHECK((layout.dividers[1].band == Rect{406, 198, 390, 8}));
    CHECK((layout.dividers[1].rect == Rect{406, 202, 390, 1}));
}

// Nested Columns splits on both sides: each subtree's rect carries the
// gutters and chrome lanes of its own splits, so the three text grids still
// sum to the root's cell count (86 after 3 lanes and 2 gutters).
void testNestedColumns() {
    PaneTree first(1);
    CHECK(first.splitLeaf(1, SplitAxis::Columns, 2));
    CHECK(first.splitLeaf(1, SplitAxis::Columns, 3));
    const PaneLayout left = first.layout(context(800, 400));
    CHECK(left.panes.size() == 3);
    CHECK(left.panes[0].paneId == 1);
    CHECK((left.panes[0].rect == Rect{0, 0, 206, 400}));
    CHECK((left.panes[0].grid == Rect{0, 0, 176, 396}));
    CHECK(left.panes[1].paneId == 3);
    CHECK((left.panes[1].rect == Rect{214, 0, 198, 400}));
    CHECK((left.panes[1].grid == Rect{214, 0, 168, 396}));
    CHECK(left.panes[2].paneId == 2);
    CHECK((left.panes[2].rect == Rect{420, 0, 374, 400}));
    CHECK((left.panes[2].grid == Rect{420, 0, 344, 396}));
    CHECK(left.panes[0].cols + left.panes[1].cols + left.panes[2].cols == 86);
    CHECK((left.dividers[0].band == Rect{412, 0, 8, 400}));
    CHECK((left.dividers[1].band == Rect{206, 0, 8, 400}));

    PaneTree second(1);
    CHECK(second.splitLeaf(1, SplitAxis::Columns, 2));
    CHECK(second.splitLeaf(2, SplitAxis::Columns, 3));
    const PaneLayout right = second.layout(context(800, 400));
    CHECK(right.panes.size() == 3);
    CHECK(right.panes[0].paneId == 1);
    CHECK((right.panes[0].rect == Rect{0, 0, 374, 400}));
    CHECK((right.panes[0].grid == Rect{0, 0, 344, 396}));
    CHECK(right.panes[1].paneId == 2);
    CHECK((right.panes[1].rect == Rect{382, 0, 206, 400}));
    CHECK((right.panes[1].grid == Rect{382, 0, 176, 396}));
    CHECK(right.panes[2].paneId == 3);
    CHECK((right.panes[2].rect == Rect{596, 0, 198, 400}));
    CHECK((right.panes[2].grid == Rect{596, 0, 168, 396}));
    CHECK(right.panes[0].cols + right.panes[1].cols + right.panes[2].cols ==
          86);
    CHECK((right.dividers[0].band == Rect{374, 0, 8, 400}));
    CHECK((right.dividers[1].band == Rect{588, 0, 8, 400}));
}

// Rows root with a Columns child: the chrome lane width is the wider child's,
// not the sum, while the horizontal divider still spans the whole width.
void testRowsRootMixed() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Rows, 2));    // 1 above, 2 below
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 3)); // 1 | 3 in the top row

    const PaneLayout layout = tree.layout(context(800, 400));
    CHECK(layout.panes.size() == 3);
    CHECK(layout.panes[0].paneId == 1);
    CHECK((layout.panes[0].rect == Rect{0, 0, 398, 198}));
    CHECK((layout.panes[0].grid == Rect{0, 0, 368, 198}));
    CHECK(layout.panes[1].paneId == 3);
    CHECK((layout.panes[1].rect == Rect{406, 0, 390, 198}));
    CHECK((layout.panes[1].grid == Rect{406, 0, 360, 198}));
    CHECK(layout.panes[2].paneId == 2);
    CHECK((layout.panes[2].rect == Rect{0, 206, 800, 180}));
    CHECK((layout.panes[2].grid == Rect{0, 206, 768, 180}));

    const PaneSpan span = tree.contentSpan();
    CHECK(span.widthPx == 2 * kPaneRightChromePx + kPaneGutterPx);
    CHECK(span.heightPx == kPaneGutterPx);

    CHECK(layout.dividers.size() == 2);
    CHECK(layout.dividers[0].axis == SplitAxis::Rows);
    CHECK((layout.dividers[0].band == Rect{0, 198, 800, 8}));
    CHECK((layout.dividers[0].rect == Rect{0, 202, 800, 1}));
    CHECK(layout.dividers[1].axis == SplitAxis::Columns);
    CHECK((layout.dividers[1].band == Rect{398, 0, 8, 198}));
}

void testRatioPreserved() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    const PaneLayout first = tree.layout(context(800, 400));
    const int splitId = first.dividers[0].splitId;
    CHECK(tree.setRatio(splitId, 0.7f));

    PaneLayout layout = tree.layout(context(800, 400));
    CHECK(layout.panes[0].cols == 64);
    CHECK(layout.panes[1].cols == 27);

    // 51 cells: 0.7 would be 36/15, but the second child keeps its minimum,
    // so the layout clamps to 31/20 without rewriting the stored ratio.
    layout = tree.layout(context(480, 400));
    CHECK(layout.panes[0].cols == 31);
    CHECK(layout.panes[1].cols == 20);
    layout = tree.layout(context(1600, 400));
    CHECK(layout.panes[0].cols == 134);
    CHECK(layout.panes[1].cols == 57);
    layout = tree.layout(context(800, 400));
    CHECK(layout.panes[0].cols == 64);
    CHECK(layout.panes[1].cols == 27);

    CHECK(!tree.setRatio(9999, 0.5f));
}

void testMinSize() {
    PaneTree tree(1);
    PaneMinSize min = tree.minSize();
    CHECK(min.cols == 20);
    CHECK(min.rows == 3);
    PaneSpan span = tree.contentSpan();
    CHECK(span.widthPx == kPaneRightChromePx);
    CHECK(span.heightPx == 0);

    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    min = tree.minSize();
    CHECK(min.cols == 40);
    CHECK(min.rows == 3);
    span = tree.contentSpan();
    CHECK(span.widthPx == 2 * kPaneRightChromePx + kPaneGutterPx);
    CHECK(span.heightPx == 0);

    CHECK(tree.splitLeaf(2, SplitAxis::Rows, 3));
    min = tree.minSize();
    CHECK(min.cols == 40);
    CHECK(min.rows == 6);
    span = tree.contentSpan();
    CHECK(span.widthPx == 2 * kPaneRightChromePx + kPaneGutterPx);
    CHECK(span.heightPx == kPaneGutterPx);

    PaneTree empty;
    min = empty.minSize();
    CHECK(min.cols == 0);
    CHECK(min.rows == 0);
    span = empty.contentSpan();
    CHECK(span.widthPx == 0);
    CHECK(span.heightPx == 0);
}

void testSplitPreview() {
    PaneTree tree(1);
    PaneLayout layout = tree.layout(context(800, 400));  // 96 cols, 22 rows

    PaneSplitPreview preview =
        splitPreview(layout, 1, SplitAxis::Columns);
    CHECK(preview.ok);
    // 91 cells after two lanes and the new gutter.
    CHECK(preview.cols == 45);
    CHECK(preview.rows == 22);

    preview = splitPreview(layout, 1, SplitAxis::Rows);
    CHECK(preview.ok);
    CHECK(preview.cols == 96);
    CHECK(preview.rows == 10);  // 21 rows after the new gutter

    // Even cells split evenly; the first (existing) pane keeps its half.
    layout = tree.layout(context(808, 400));  // 92 cells after the reservations
    preview = splitPreview(layout, 1, SplitAxis::Columns);
    CHECK(preview.ok);
    CHECK(preview.cols == 46);

    // Below two minimum leaves the preview is refused.
    layout = tree.layout(context(312, 108));  // 39 cols, 6 rows
    CHECK(!splitPreview(layout, 1, SplitAxis::Columns).ok);
    CHECK(!splitPreview(layout, 1, SplitAxis::Rows).ok);
    CHECK(!splitPreview(layout, 99, SplitAxis::Columns).ok);
}

void testRemoveLeaf() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    CHECK(tree.splitLeaf(2, SplitAxis::Rows, 3));

    CHECK(tree.removeLeaf(2) == 3);
    CHECK(tree.paneCount() == 2);
    CHECK(tree.contains(1));
    CHECK(tree.contains(3));
    CHECK(!tree.contains(2));

    PaneLayout layout = tree.layout(context(800, 400));
    CHECK(layout.panes.size() == 2);
    CHECK(layout.panes[0].paneId == 1);
    CHECK(layout.panes[1].paneId == 3);
    CHECK(layout.dividers.size() == 1);

    CHECK(tree.removeLeaf(3) == 1);
    CHECK(tree.paneCount() == 1);
    CHECK(tree.contains(1));
    CHECK(tree.firstLeaf() == 1);

    CHECK(tree.removeLeaf(1) == 0);
    CHECK(tree.empty());
    CHECK(tree.removeLeaf(1) == 0);  // idempotent
}

void testFocusNeighbor() {
    // 2x2: left column has 1 (top) and 3 (bottom), right column has 2 (top)
    // and 4 (bottom).
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    CHECK(tree.splitLeaf(1, SplitAxis::Rows, 3));
    CHECK(tree.splitLeaf(2, SplitAxis::Rows, 4));
    const PaneLayout layout = tree.layout(context(800, 400));

    CHECK(focusNeighbor(layout, 1, PaneDirection::Right) == 2);
    CHECK(focusNeighbor(layout, 1, PaneDirection::Down) == 3);
    CHECK(focusNeighbor(layout, 1, PaneDirection::Left) == 0);
    CHECK(focusNeighbor(layout, 1, PaneDirection::Up) == 0);

    CHECK(focusNeighbor(layout, 4, PaneDirection::Left) == 3);
    CHECK(focusNeighbor(layout, 4, PaneDirection::Up) == 2);
    CHECK(focusNeighbor(layout, 4, PaneDirection::Right) == 0);
    CHECK(focusNeighbor(layout, 4, PaneDirection::Down) == 0);

    CHECK(focusNeighbor(layout, 99, PaneDirection::Right) == 0);

    // Tie-break: the left pane spans the full height and the right column has
    // two panes. Both right panes are equally far and overlap equally, so the
    // topmost (tree order) wins.
    PaneTree tie(1);
    CHECK(tie.splitLeaf(1, SplitAxis::Columns, 2));
    CHECK(tie.splitLeaf(2, SplitAxis::Rows, 3));
    const PaneLayout tieLayout = tie.layout(context(800, 400));
    CHECK(focusNeighbor(tieLayout, 1, PaneDirection::Right) == 2);
}

void testResizePane() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    const PaneLayoutContext ctx = context(800, 400);

    // Pane 1 is the first child: Left has no matching ancestor, Right grows.
    CHECK(!tree.resizePane(1, PaneDirection::Left, ctx));
    CHECK(tree.resizePane(1, PaneDirection::Right, ctx));
    PaneLayout layout = tree.layout(ctx);
    CHECK(layout.panes[0].cols == 47);
    CHECK(layout.panes[1].cols == 44);

    // Pane 2 is the second child: Left grows it back.
    CHECK(tree.resizePane(2, PaneDirection::Left, ctx));
    layout = tree.layout(ctx);
    CHECK(layout.panes[0].cols == 46);
    CHECK(layout.panes[1].cols == 45);

    // At the minimum the move is refused instead of clamping silently.
    // 388 px = 40 cells + two chrome lanes + the gutter, so each side holds
    // exactly 20 text cells.
    const PaneLayoutContext small = context(388, 400);
    PaneTree minimum(1);
    CHECK(minimum.splitLeaf(1, SplitAxis::Columns, 2));
    CHECK(!minimum.resizePane(1, PaneDirection::Right, small));
    CHECK(!minimum.resizePane(2, PaneDirection::Left, small));
}

void testResizeNested() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    CHECK(tree.splitLeaf(2, SplitAxis::Rows, 3));
    const PaneLayoutContext ctx = context(800, 400);

    // Pane 2 is in the second child of the root Columns split, so its right
    // edge is the window edge: Right is a no-op, Left moves the root divider.
    CHECK(!tree.resizePane(2, PaneDirection::Right, ctx));
    CHECK(tree.resizePane(2, PaneDirection::Left, ctx));
    PaneLayout layout = tree.layout(ctx);
    CHECK(layout.panes[1].cols == 46);
    CHECK(layout.panes[2].cols == 46);

    // Down moves the Rows divider inside the right column.
    CHECK(tree.resizePane(2, PaneDirection::Down, ctx));
    layout = tree.layout(ctx);
    CHECK(layout.panes[1].rows == 12);
    CHECK(layout.panes[2].rows == 9);
}

void testDragDivider() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    const PaneLayoutContext ctx = context(800, 400);
    const int splitId = tree.layout(ctx).dividers[0].splitId;

    CHECK(tree.dragDivider(splitId, 600, ctx));  // (600 - 30 - 4) / 8 -> 71
    PaneLayout layout = tree.layout(ctx);
    CHECK(layout.panes[0].cols == 71);
    CHECK(layout.panes[1].cols == 20);

    CHECK(!tree.dragDivider(splitId, 600, ctx));  // unchanged
    CHECK(tree.dragDivider(splitId, 0, ctx));     // clamp to 20/71
    layout = tree.layout(ctx);
    CHECK(layout.panes[0].cols == 20);
    CHECK(layout.panes[1].cols == 71);

    CHECK(tree.dragDivider(splitId, 800, ctx));  // clamp to 71/20
    layout = tree.layout(ctx);
    CHECK(layout.panes[0].cols == 71);
    CHECK(layout.panes[1].cols == 20);

    CHECK(!tree.dragDivider(9999, 100, ctx));

    PaneTree rows(1);
    CHECK(rows.splitLeaf(1, SplitAxis::Rows, 2));
    const int rowSplit = rows.layout(ctx).dividers[0].splitId;
    CHECK(rows.dragDivider(rowSplit, 100, ctx));  // (100 - 4) / 18 = 5.33 -> 5
    layout = rows.layout(ctx);
    CHECK(layout.panes[0].rows == 5);
    CHECK(layout.panes[1].rows == 16);
}

// A zoomed pane is the only slot in the layout: it fills the content rect,
// reserves the usual right chrome lane, has no divider, and the cell counts
// match a one-pane tree at the same content size.
void testZoomedPaneLayout() {
    const PaneLayout layout = zoomedPaneLayout(7, context(800, 400));
    CHECK(layout.panes.size() == 1);
    CHECK(layout.dividers.empty());
    CHECK(layout.panes[0].paneId == 7);
    CHECK((layout.panes[0].rect == Rect{0, 0, 800, 400}));
    CHECK(layout.panes[0].cols == 96);  // (800 - 30) / 8
    CHECK(layout.panes[0].rows == 22);  // 400 / 18
    CHECK((layout.panes[0].grid == Rect{0, 0, 768, 396}));
    CHECK(layout.totalCols == 96);
    CHECK(layout.totalRows == 22);
    CHECK(layout.gutterPx == kPaneGutterPx);
    CHECK(layout.chromePx == kPaneRightChromePx);

    // The same pane inside a split tree keeps its narrower slot; zoom ignores
    // the tree and is not a tree operation.
    PaneTree tree(7);
    CHECK(tree.splitLeaf(7, SplitAxis::Columns, 8));
    const PaneLayout normal = tree.layout(context(800, 400));
    CHECK(normal.panes[0].cols < layout.panes[0].cols);
    CHECK(normal.dividers.size() == 1);

    // The content origin (padding plus tab bar already removed) is kept.
    PaneLayoutContext offset = context(400, 200);
    offset.content = Rect{12, 40, 400, 200};
    const PaneLayout moved = zoomedPaneLayout(3, offset);
    CHECK((moved.panes[0].rect == Rect{12, 40, 400, 200}));
    CHECK((moved.panes[0].grid == Rect{12, 40, 368, 198}));

    // Hit-testing agrees with the single slot and finds no divider.
    CHECK(paneAt(layout, 100, 100) == 7);
    CHECK(paneAt(layout, 799, 399) == 7);
    CHECK(paneAt(layout, 800, 100) == 0);
    CHECK(dividerAt(layout, 402, 100) == nullptr);

    // A zero id asks for nothing.
    CHECK(zoomedPaneLayout(0, context(800, 400)).panes.empty());

    // Degenerate content: no negative cells, no negative rects, no crash.
    const PaneLayout tiny = zoomedPaneLayout(5, context(10, 10));
    CHECK(tiny.panes.size() == 1);
    CHECK(tiny.panes[0].cols == 0);
    CHECK(tiny.panes[0].rows == 0);
    CHECK(tiny.panes[0].grid.w == 0 && tiny.panes[0].grid.h == 0);
    CHECK(tiny.panes[0].rect.w == 10 && tiny.panes[0].rect.h == 10);
    CHECK(tiny.totalCols == 0 && tiny.totalRows == 0);

    PaneLayoutContext negative = context(0, 0);
    negative.content = Rect{0, 0, -50, -10};
    const PaneLayout bad = zoomedPaneLayout(5, negative);
    CHECK(bad.panes.size() == 1);
    CHECK(bad.panes[0].rect.w == 0 && bad.panes[0].rect.h == 0);
    CHECK(bad.panes[0].cols == 0 && bad.panes[0].rows == 0);

    // A zero cell size still lays out (metrics are clamped to one pixel).
    PaneLayoutContext zeroCells = context(800, 400, 0, 0);
    const PaneLayout coarse = zoomedPaneLayout(9, zeroCells);
    CHECK(coarse.panes[0].cols == 770);
    CHECK(coarse.panes[0].rows == 400);
}

void testDegenerateSizes() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));

    PaneLayout layout = tree.layout(context(0, 0));
    CHECK(layout.panes.size() == 2);
    CHECK(layout.panes[0].cols == 0);
    CHECK(layout.panes[0].rows == 0);
    CHECK(layout.dividers.empty());
    CHECK(layout.totalCols == 0);
    CHECK(layout.totalRows == 0);

    layout = tree.layout(context(10, 10));
    CHECK(layout.panes.size() == 2);
    CHECK(layout.dividers.empty());
    for (const PaneSlot& slot : layout.panes) {
        CHECK(slot.rect.w >= 0);
        CHECK(slot.rect.h >= 0);
        CHECK(slot.rect.x >= 0);
        CHECK(slot.rect.x + slot.rect.w <= 10);
        CHECK(slot.grid.x + slot.grid.w <= slot.rect.x + slot.rect.w);
        CHECK(slot.grid.y + slot.grid.h <= slot.rect.y + slot.rect.h);
        CHECK(slot.cols >= 0);
        CHECK(slot.rows >= 0);
    }

    // A content rect below two minimum leaves still lays out without
    // pretending the minimum holds.
    layout = tree.layout(context(100, 40));
    CHECK(layout.panes.size() == 2);
    CHECK(layout.panes[0].cols + layout.panes[1].cols <= 12);
    for (const PaneSlot& slot : layout.panes) {
        CHECK(slot.grid.w == slot.cols * layout.cellW);
        CHECK(slot.grid.h == slot.rows * layout.cellH);
        CHECK(slot.grid.x + slot.grid.w <= slot.rect.x + slot.rect.w);
    }
}

}  // namespace

int main() {
    testLeafLayout();
    testSplitColumns();
    testSplitRows();
    testOddCells();
    testNestedLayout();
    testNestedColumns();
    testRowsRootMixed();
    testRatioPreserved();
    testMinSize();
    testSplitPreview();
    testRemoveLeaf();
    testFocusNeighbor();
    testResizePane();
    testResizeNested();
    testDragDivider();
    testZoomedPaneLayout();
    testDegenerateSizes();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
