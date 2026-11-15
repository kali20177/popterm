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
    CHECK(layout.panes[0].cols == 100);
    CHECK(layout.panes[0].rows == 22);  // 400 / 18 = 22.22
    CHECK((layout.panes[0].rect == Rect{0, 0, 800, 396}));
    CHECK(layout.totalCols == 100);
    CHECK(layout.totalRows == 22);
    CHECK(layout.dividers.empty());

    const PaneMinSize min = tree.minSize();
    CHECK(min.cols == 20);
    CHECK(min.rows == 3);
}

void testSplitColumns() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    CHECK(tree.paneCount() == 2);
    CHECK(tree.contains(1) && tree.contains(2));

    const PaneLayout layout = tree.layout(context(800, 400));
    CHECK(layout.panes.size() == 2);
    CHECK(layout.panes[0].paneId == 1);
    CHECK(layout.panes[0].cols == 50);
    CHECK((layout.panes[0].rect == Rect{0, 0, 400, 396}));
    CHECK(layout.panes[1].paneId == 2);
    CHECK(layout.panes[1].cols == 50);
    CHECK((layout.panes[1].rect == Rect{400, 0, 400, 396}));

    CHECK(layout.dividers.size() == 1);
    const PaneDivider& divider = layout.dividers[0];
    CHECK(divider.axis == SplitAxis::Columns);
    CHECK((divider.rect == Rect{400, 0, 1, 396}));
    CHECK((divider.hit == Rect{397, 0, 6, 396}));
    CHECK(divider.firstCells == 50);
    CHECK(divider.secondCells == 50);
    CHECK(divider.totalCells == 100);

    // The focused pane's right border is the divider pixel.
    const PaneBorderRects border = paneBorderRects(layout.panes[0].rect);
    CHECK(border.right == divider.rect);
    CHECK((border.left == Rect{-1, 0, 1, 396}));
    CHECK((border.top == Rect{0, -1, 400, 1}));
    CHECK((border.bottom == Rect{0, 396, 400, 1}));

    CHECK(paneAt(layout, 100, 100) == 1);
    CHECK(paneAt(layout, 400, 100) == 2);  // boundary pixel is the second pane
    CHECK(paneAt(layout, 900, 100) == 0);
    CHECK(dividerAt(layout, 397, 100) == &layout.dividers[0]);
    CHECK(dividerAt(layout, 400, 100) == &layout.dividers[0]);
    CHECK(dividerAt(layout, 402, 100) == &layout.dividers[0]);
    CHECK(dividerAt(layout, 396, 100) == nullptr);
    CHECK(dividerAt(layout, 403, 100) == nullptr);
}

void testSplitRows() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Rows, 2));

    const PaneLayout layout = tree.layout(context(800, 400));
    CHECK(layout.panes.size() == 2);
    CHECK(layout.panes[0].rows == 11);
    CHECK((layout.panes[0].rect == Rect{0, 0, 800, 198}));
    CHECK(layout.panes[1].rows == 11);
    CHECK((layout.panes[1].rect == Rect{0, 198, 800, 198}));

    CHECK(layout.dividers.size() == 1);
    const PaneDivider& divider = layout.dividers[0];
    CHECK(divider.axis == SplitAxis::Rows);
    CHECK((divider.rect == Rect{0, 198, 800, 1}));
    CHECK((divider.hit == Rect{0, 195, 800, 6}));
    CHECK(divider.firstCells == 11);
    CHECK(divider.secondCells == 11);
    CHECK(divider.totalCells == 22);

    const PaneBorderRects border = paneBorderRects(layout.panes[0].rect);
    CHECK(border.bottom == divider.rect);
}

void testOddCells() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    // 808 / 8 = 101 columns: lround(50.5) gives the first child 51.
    PaneLayout layout = tree.layout(context(808, 400));
    CHECK(layout.panes[0].cols == 51);
    CHECK(layout.panes[1].cols == 50);

    PaneTree rows(1);
    CHECK(rows.splitLeaf(1, SplitAxis::Rows, 2));
    // 414 / 18 = 23 rows: lround(11.5) gives the first child 12.
    layout = rows.layout(context(800, 414));
    CHECK(layout.panes[0].rows == 12);
    CHECK(layout.panes[1].rows == 11);
}

void testNestedLayout() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    CHECK(tree.splitLeaf(2, SplitAxis::Rows, 3));

    const PaneLayout layout = tree.layout(context(800, 400));
    CHECK(layout.panes.size() == 3);
    CHECK(layout.panes[0].paneId == 1);
    CHECK((layout.panes[0].rect == Rect{0, 0, 400, 396}));
    CHECK(layout.panes[1].paneId == 2);
    CHECK((layout.panes[1].rect == Rect{400, 0, 400, 198}));
    CHECK(layout.panes[2].paneId == 3);
    CHECK((layout.panes[2].rect == Rect{400, 198, 400, 198}));

    CHECK(layout.dividers.size() == 2);
    CHECK(layout.dividers[0].axis == SplitAxis::Columns);
    CHECK((layout.dividers[0].rect == Rect{400, 0, 1, 396}));
    CHECK(layout.dividers[1].axis == SplitAxis::Rows);
    CHECK((layout.dividers[1].rect == Rect{400, 198, 400, 1}));
}

void testRatioPreserved() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    const PaneLayout first = tree.layout(context(800, 400));
    const int splitId = first.dividers[0].splitId;
    CHECK(tree.setRatio(splitId, 0.7f));

    PaneLayout layout = tree.layout(context(800, 400));
    CHECK(layout.panes[0].cols == 70);
    CHECK(layout.panes[1].cols == 30);

    // 60 cells: 0.7 would be 42/18, but the second child keeps its minimum,
    // so the layout clamps to 40/20 without rewriting the stored ratio.
    layout = tree.layout(context(480, 400));
    CHECK(layout.panes[0].cols == 40);
    CHECK(layout.panes[1].cols == 20);
    layout = tree.layout(context(1600, 400));
    CHECK(layout.panes[0].cols == 140);
    CHECK(layout.panes[1].cols == 60);
    layout = tree.layout(context(800, 400));
    CHECK(layout.panes[0].cols == 70);
    CHECK(layout.panes[1].cols == 30);

    CHECK(!tree.setRatio(9999, 0.5f));
}

void testMinSize() {
    PaneTree tree(1);
    PaneMinSize min = tree.minSize();
    CHECK(min.cols == 20);
    CHECK(min.rows == 3);

    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    min = tree.minSize();
    CHECK(min.cols == 40);
    CHECK(min.rows == 3);

    CHECK(tree.splitLeaf(2, SplitAxis::Rows, 3));
    min = tree.minSize();
    CHECK(min.cols == 40);
    CHECK(min.rows == 6);

    PaneTree empty;
    min = empty.minSize();
    CHECK(min.cols == 0);
    CHECK(min.rows == 0);
}

void testSplitPreview() {
    PaneTree tree(1);
    PaneLayout layout = tree.layout(context(800, 400));  // 100 cols, 22 rows

    PaneSplitPreview preview =
        splitPreview(layout, 1, SplitAxis::Columns);
    CHECK(preview.ok);
    CHECK(preview.cols == 50);
    CHECK(preview.rows == 22);

    preview = splitPreview(layout, 1, SplitAxis::Rows);
    CHECK(preview.ok);
    CHECK(preview.cols == 100);
    CHECK(preview.rows == 11);

    // Odd cells go to the existing (first) pane, matching splitLeaf's 0.5
    // ratio.
    layout = tree.layout(context(808, 400));  // 101 cols
    preview = splitPreview(layout, 1, SplitAxis::Columns);
    CHECK(preview.ok);
    CHECK(preview.cols == 50);

    // Below two minimum leaves the preview is refused.
    layout = tree.layout(context(312, 108));  // 39 cols, 6 rows
    CHECK(!splitPreview(layout, 1, SplitAxis::Columns).ok);
    CHECK(splitPreview(layout, 1, SplitAxis::Rows).ok);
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
    CHECK(layout.panes[0].cols == 51);
    CHECK(layout.panes[1].cols == 49);

    // Pane 2 is the second child: Left grows it back.
    CHECK(tree.resizePane(2, PaneDirection::Left, ctx));
    layout = tree.layout(ctx);
    CHECK(layout.panes[0].cols == 50);
    CHECK(layout.panes[1].cols == 50);

    // At the minimum the move is refused instead of clamping silently.
    const PaneLayoutContext small = context(320, 400);  // 40 cols, 20/20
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
    CHECK(layout.panes[1].cols == 51);
    CHECK(layout.panes[2].cols == 51);

    // Down moves the Rows divider inside the right column.
    CHECK(tree.resizePane(2, PaneDirection::Down, ctx));
    layout = tree.layout(ctx);
    CHECK(layout.panes[1].rows == 12);
    CHECK(layout.panes[2].rows == 10);
}

void testDragDivider() {
    PaneTree tree(1);
    CHECK(tree.splitLeaf(1, SplitAxis::Columns, 2));
    const PaneLayoutContext ctx = context(800, 400);
    const int splitId = tree.layout(ctx).dividers[0].splitId;

    CHECK(tree.dragDivider(splitId, 600, ctx));  // 600 / 8 = 75
    PaneLayout layout = tree.layout(ctx);
    CHECK(layout.panes[0].cols == 75);
    CHECK(layout.panes[1].cols == 25);

    CHECK(!tree.dragDivider(splitId, 600, ctx));  // unchanged
    CHECK(tree.dragDivider(splitId, 0, ctx));     // clamp to 20/80
    layout = tree.layout(ctx);
    CHECK(layout.panes[0].cols == 20);
    CHECK(layout.panes[1].cols == 80);

    CHECK(tree.dragDivider(splitId, 800, ctx));  // clamp to 80/20
    layout = tree.layout(ctx);
    CHECK(layout.panes[0].cols == 80);
    CHECK(layout.panes[1].cols == 20);

    CHECK(!tree.dragDivider(9999, 100, ctx));

    PaneTree rows(1);
    CHECK(rows.splitLeaf(1, SplitAxis::Rows, 2));
    const int rowSplit = rows.layout(ctx).dividers[0].splitId;
    CHECK(rows.dragDivider(rowSplit, 100, ctx));  // 100 / 18 = 5
    layout = rows.layout(ctx);
    CHECK(layout.panes[0].rows == 5);
    CHECK(layout.panes[1].rows == 17);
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
        CHECK(slot.cols >= 0);
        CHECK(slot.rows >= 0);
    }

    // A content rect below two minimum leaves still lays out without
    // pretending the minimum holds.
    layout = tree.layout(context(100, 40));
    CHECK(layout.panes.size() == 2);
    CHECK(layout.panes[0].cols + layout.panes[1].cols <= 12);
}

}  // namespace

int main() {
    testLeafLayout();
    testSplitColumns();
    testSplitRows();
    testOddCells();
    testNestedLayout();
    testRatioPreserved();
    testMinSize();
    testSplitPreview();
    testRemoveLeaf();
    testFocusNeighbor();
    testResizePane();
    testResizeNested();
    testDragDivider();
    testDegenerateSizes();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
