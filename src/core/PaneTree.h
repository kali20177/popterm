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
//   * Pane rects are the exact grid area in window points: panes tile the
//     content rect in whole cells and the divider is drawn on the boundary
//     pixel at the first child's right/bottom edge, with no gap reserved.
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

struct PaneMinSize {
    int cols = 0;
    int rows = 0;
};

// One leaf in a laid-out tree.
struct PaneSlot {
    int paneId = 0;
    Rect rect;     // exact grid area in window points
    int cols = 0;  // whole cells the rect holds
    int rows = 0;
};

// One split's divider in a laid-out tree. `rect` is the 1 px line (the first
// pixel column/row of the second child); `hit` is the 6 px drag band centered
// on it. `area` is the split's full rect and the cell counts are the values
// the layout used, so a drag can turn a pointer coordinate into cells without
// re-deriving the tree.
struct PaneDivider {
    int splitId = 0;
    SplitAxis axis = SplitAxis::Columns;
    Rect rect;
    Rect hit;
    Rect area;
    int firstCells = 0;
    int secondCells = 0;
    int totalCells = 0;
};

struct PaneLayout {
    std::vector<PaneSlot> panes;  // tree order (depth-first)
    std::vector<PaneDivider> dividers;
    int totalCols = 0;  // whole cells in the content rect
    int totalRows = 0;
};

// Layout input: the window content area (padding and tab bar already
// removed), the cell metrics and the leaf minimum.
struct PaneLayoutContext {
    Rect content;
    int cellW = 1;
    int cellH = 1;
    int minCols = kPaneMinCols;
    int minRows = kPaneMinRows;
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

    // Smallest content size in cells for the whole tree.
    PaneMinSize minSize(int minCols = kPaneMinCols,
                        int minRows = kPaneMinRows) const;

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
// pane (padding, leftover pixels, tab bar); `dividerAt` returns the divider
// whose 6 px band contains the point, or nullptr. Callers check dividers
// first so a drag never starts a selection.
int paneAt(const PaneLayout& layout, int x, int y);
const PaneDivider* dividerAt(const PaneLayout& layout, int x, int y);

}  // namespace pt
