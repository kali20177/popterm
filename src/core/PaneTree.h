// Per-tab pane tree: recursive binary splits and their pure geometry.
//
// A tab owns one tree. Leaves carry a pane id (the app maps it to a terminal
// session); splits carry an axis, a ratio and two children. The tree owns no
// SDL, renderer or engine state: layout, minimum size, focus navigation,
// keyboard resizing and divider hit-testing are plain integer/float math so
// the app, the renderer and the headless tests agree on one definition.
//
// Conventions:
//   * SplitAxis::Columns: children side by side, divider vertical. This is
//     the config key `split_vertical` (new pane to the right).
//   * SplitAxis::Rows: children stacked, divider horizontal. This is
//     `split_horizontal` (new pane below).
//   * Pane rects are the pane's whole area in window points. Each split
//     reserves a fixed pixel gutter between its children and every pane
//     reserves a right-edge chrome lane; the 1 px divider line is centered in
//     the gutter, and the text grid stops before the chrome lane, so neither
//     the line nor the overlay scrollbar/rail ever touches a cell.
//   * Ratios are the first child's share of the cells along the axis. Layout
//     rounds to whole cells and clamps to the minimum, but never rewrites the
//     stored ratio, so a window shrunk below the clamp restores the user's
//     ratio when it grows again.
#pragma once

#include <cstddef>
#include <memory>
#include <vector>

#include "core/Types.h"

namespace pt {

enum class SplitAxis { Columns, Rows };

enum class PaneDirection { Left, Right, Up, Down };

// Leaf minimum, in cells. The app uses the same numbers for the window
// minimum; a split is allowed only when the focused pane can hold two leaves
// of this size along the axis (40 columns or 6 rows).
inline constexpr int kPaneMinCols = 20;
inline constexpr int kPaneMinRows = 3;

// Blank band reserved between the two children of every split. The divider
// line is drawn in the middle of it, leaving the panes' text a few pixels
// clear of the line on both sides.
inline constexpr int kPaneGutterPx = 8;

// Right-edge chrome reserved inside every pane: the marker rail (20 px), its
// 2 px gap and the scrollbar (8 px). The text grid stops before this lane, so
// neither overlay can cover a cell. Constants live in core/Rail.h and
// core/GridGeometry.h; PaneTree.cpp static_asserts they still fit.
inline constexpr int kPaneRightChromePx = 30;

struct PaneMinSize {
    int cols = 0;
    int rows = 0;
};

// One leaf in a laid-out tree. `rect` is the whole pane (text plus the right
// chrome lane) and is what hit-testing, the focus frame and divider spacing
// use. `grid` is the exact text area inside it: cols x rows whole cells,
// ending before the chrome lane.
struct PaneSlot {
    int paneId = 0;
    Rect rect;
    Rect grid;
    int cols = 0;
    int rows = 0;
};

// One split's divider in a laid-out tree. `band` is the gutter between the
// children; `rect` is the 1 px line centered in it; `hit` is the band itself
// (the drag target). `area` is the split's full rect, `firstSpanPx` is the
// first child's non-cell pixels along the axis (gutter + chrome lane), and
// the cell counts are the values the layout used, so a drag can turn a
// pointer coordinate into cells without re-deriving the tree.
struct PaneDivider {
    int splitId = 0;
    SplitAxis axis = SplitAxis::Columns;
    Rect band;
    Rect rect;
    Rect hit;
    Rect area;
    int firstCells = 0;
    int secondCells = 0;
    int totalCells = 0;
    int firstSpanPx = 0;
};

struct PaneLayout {
    std::vector<PaneSlot> panes;  // tree order (depth-first)
    std::vector<PaneDivider> dividers;
    // Whole text cells across the content rect, gutters and chrome removed.
    int totalCols = 0;
    int totalRows = 0;
    int cellW = 1;  // metrics the layout used; splitPreview needs them
    int cellH = 1;
    int gutterPx = kPaneGutterPx;
    int chromePx = kPaneRightChromePx;
};

// Pixels outside the text cells in a laid-out tree: split gutters plus every
// pane's right chrome lane. A window sized exactly to `cells * cell + span`
// shows every text grid without leftover pixels.
struct PaneSpan {
    int widthPx = 0;
    int heightPx = 0;
};

// Layout input: the window content area (padding and tab bar already
// removed), the cell metrics, the leaf minimum, the split gutter and the
// per-pane right chrome lane.
struct PaneLayoutContext {
    Rect content;
    int cellW = 1;
    int cellH = 1;
    int minCols = kPaneMinCols;
    int minRows = kPaneMinRows;
    int gutterPx = kPaneGutterPx;
    int rightChromePx = kPaneRightChromePx;
};

class PaneTree {
public:
    PaneTree();
    explicit PaneTree(int paneId);

    PaneTree(PaneTree&&) noexcept;
    PaneTree& operator=(PaneTree&&) noexcept;
    ~PaneTree();
    PaneTree(const PaneTree&) = delete;
    PaneTree& operator=(const PaneTree&) = delete;

    bool empty() const { return !root_; }
    int paneCount() const;
    bool contains(int paneId) const;
    // First leaf in tree order; 0 when the tree is empty.
    int firstLeaf() const;

    // Replaces the leaf `paneId` with a split whose first child is the old
    // leaf and whose second child is a new leaf `newPaneId` (ratio 0.5).
    // Fails when the leaf is missing, `newPaneId` is already present, or
    // either id is 0. The caller checks splitPreview() before spawning a
    // session.
    bool splitLeaf(int paneId, SplitAxis axis, int newPaneId);

    // Removes a leaf and replaces its parent split with the sibling subtree.
    // Returns the sibling subtree's first leaf (the app's focus fallback), or
    // 0 when the tree becomes empty or the leaf is missing.
    int removeLeaf(int paneId);

    // Sets a split's first-child share. The ratio is clamped to [0, 1]; the
    // layout applies the cell minimum. Returns false when the split is gone.
    bool setRatio(int splitId, float ratio);

    // Lays the tree out into `ctx.content`. An empty tree gives an empty
    // layout; a content rect smaller than the minimum degrades gracefully
    // (no negative cells, no out-of-bounds rects).
    PaneLayout layout(const PaneLayoutContext& ctx) const;

    // Smallest content size in cells for the whole tree. Gutters and chrome
    // lanes are not included; contentSpan() reports those pixels.
    PaneMinSize minSize(int minCols = kPaneMinCols,
                        int minRows = kPaneMinRows) const;

    // Pixels the tree spends outside its text cells. Empty tree: zero.
    PaneSpan contentSpan(int gutterPx = kPaneGutterPx,
                         int chromePx = kPaneRightChromePx) const;

    // Keyboard resize: finds the nearest ancestor split whose divider is the
    // focused pane's edge in `dir` and moves it by one cell. Returns true when
    // a ratio changed; false when no such ancestor exists or the move would
    // push a child below the minimum.
    bool resizePane(int paneId, PaneDirection dir,
                    const PaneLayoutContext& ctx);

    // Divider drag: moves the split's divider to the cell under `pointer`
    // (x for Columns, y for Rows), clamped so both children keep the
    // minimum. Returns true when the ratio changed.
    bool dragDivider(int splitId, int pointer, const PaneLayoutContext& ctx);

private:
    struct Node;
    struct PathStep {
        Node* node = nullptr;
        bool firstChild = false;
    };

    static int firstLeafOf(const Node& node);
    static int countLeaves(const Node& node);
    static PaneSpan spanOf(const Node& node, int gutterPx, int chromePx);
    static bool containsPane(const Node& node, int paneId);
    static Node* findLeaf(Node& node, int paneId);
    static Node* findSplit(Node& node, int splitId);
    static Node* findLeafWithParent(Node& node, int paneId, Node** parent,
                                    bool* firstChild);
    static void layoutNode(const Node& node, const Rect& rect,
                           const PaneLayoutContext& ctx, PaneLayout& out);
    static PaneMinSize minSizeOf(const Node& node, int minCols, int minRows);
    static bool findPath(Node& node, int paneId, std::vector<PathStep>& path);
    static const PaneDivider* findDivider(const PaneLayout& layout,
                                          int splitId);

    std::unique_ptr<Node> root_;
    int nextSplitId_ = 1;
};

// Layout for one zoomed pane: a single slot covering `ctx.content`, with the
// usual right chrome lane reserved inside it and no dividers at all. The
// hidden panes simply do not appear, so a resize loop that walks
// `layout.panes` leaves their PTYs and scrollback untouched. A zero pane id
// gives an empty layout; a content rect below one cell degrades to zero cells
// without going negative.
PaneLayout zoomedPaneLayout(int paneId, const PaneLayoutContext& ctx);

// Spatial focus navigation over a laid-out tree: the nearest pane whose rect
// lies entirely beyond the focused pane's edge in `dir` and overlaps it on
// the perpendicular axis. Returns 0 when there is no such pane (no wrap).
int focusNeighbor(const PaneLayout& layout, int paneId, PaneDirection dir);

// Cells the new (second) leaf will get when `paneId` is split along `axis`.
// The app spawns the session at this size before inserting the leaf, so a
// failed spawn never mutates the tree. `ok` is false when the split is not
// possible (missing pane or less than two minimum leaves).
struct PaneSplitPreview {
    bool ok = false;
    int cols = 0;
    int rows = 0;
};
PaneSplitPreview splitPreview(const PaneLayout& layout, int paneId,
                              SplitAxis axis, int minCols = kPaneMinCols,
                              int minRows = kPaneMinRows);

// One-pixel focus-border segments just outside a pane's grid rect. On a
// shared edge the segment coincides with the divider; the painter draws
// dividers first and borders second so the focused pane's frame wins.
struct PaneBorderRects {
    Rect left;
    Rect top;
    Rect right;
    Rect bottom;
};
PaneBorderRects paneBorderRects(const Rect& pane);

// Hit-testing helpers. `paneAt` returns 0 when the point is outside every
// pane (padding, gutter, leftover pixels, tab bar); `dividerAt` returns the
// divider whose gutter band contains the point, or nullptr. Callers check
// dividers first so a drag never starts a selection.
int paneAt(const PaneLayout& layout, int x, int y);
const PaneDivider* dividerAt(const PaneLayout& layout, int x, int y);

}  // namespace pt
