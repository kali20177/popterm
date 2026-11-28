// Pane tree: pure layout and interaction math for a tab's split panes.
#include "core/PaneTree.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/GridGeometry.h"
#include "core/Rail.h"

namespace pt {

static_assert(kPaneRightChromePx ==
                  kRailWidthPx + kRailScrollbarGapPx + kScrollbarWidthPx,
              "pane chrome lane must exactly fit the rail and scrollbar");

struct PaneTree::Node {
    bool leaf = true;
    int paneId = 0;
    int splitId = 0;
    SplitAxis axis = SplitAxis::Columns;
    float ratio = 0.5f;
    std::unique_ptr<Node> first;
    std::unique_ptr<Node> second;
};

PaneTree::PaneTree() = default;

PaneTree::PaneTree(int paneId) {
    if (paneId == 0) return;
    root_ = std::make_unique<Node>();
    root_->paneId = paneId;
}

// Defined here so unique_ptr<Node> sees the complete type. Declaring the
// destructor in the header keeps Node private without exposing its layout.
PaneTree::PaneTree(PaneTree&&) noexcept = default;
PaneTree& PaneTree::operator=(PaneTree&&) noexcept = default;
PaneTree::~PaneTree() = default;

int PaneTree::firstLeafOf(const Node& node) {
    if (node.leaf) return node.paneId;
    if (node.first) {
        const int id = firstLeafOf(*node.first);
        if (id != 0) return id;
    }
    if (node.second) return firstLeafOf(*node.second);
    return 0;
}

int PaneTree::countLeaves(const Node& node) {
    if (node.leaf) return node.paneId != 0 ? 1 : 0;
    int count = 0;
    if (node.first) count += countLeaves(*node.first);
    if (node.second) count += countLeaves(*node.second);
    return count;
}

PaneSpan PaneTree::spanOf(const Node& node, int gutterPx, int chromePx) {
    if (node.leaf) return PaneSpan{chromePx, 0};
    const PaneSpan a =
        node.first ? spanOf(*node.first, gutterPx, chromePx) : PaneSpan{};
    const PaneSpan b =
        node.second ? spanOf(*node.second, gutterPx, chromePx) : PaneSpan{};
    // A Columns split puts the children side by side, so their widths (and
    // their chrome lanes) add; a Rows split stacks them, so the width is the
    // wider child's and the heights add. The node's own gutter belongs to the
    // axis it splits.
    if (node.axis == SplitAxis::Columns) {
        return PaneSpan{a.widthPx + gutterPx + b.widthPx,
                        std::max(a.heightPx, b.heightPx)};
    }
    return PaneSpan{std::max(a.widthPx, b.widthPx),
                    a.heightPx + gutterPx + b.heightPx};
}

bool PaneTree::containsPane(const Node& node, int paneId) {
    if (node.leaf) return node.paneId == paneId;
    if (node.first && containsPane(*node.first, paneId)) return true;
    return node.second && containsPane(*node.second, paneId);
}

PaneTree::Node* PaneTree::findLeaf(Node& node, int paneId) {
    if (node.leaf) return node.paneId == paneId ? &node : nullptr;
    if (node.first) {
        if (Node* found = findLeaf(*node.first, paneId)) return found;
    }
    if (node.second) return findLeaf(*node.second, paneId);
    return nullptr;
}

PaneTree::Node* PaneTree::findSplit(Node& node, int splitId) {
    if (node.leaf) return nullptr;
    if (node.splitId == splitId) return &node;
    if (node.first) {
        if (Node* found = findSplit(*node.first, splitId)) return found;
    }
    if (node.second) return findSplit(*node.second, splitId);
    return nullptr;
}

PaneTree::Node* PaneTree::findLeafWithParent(Node& node, int paneId,
                                             Node** parent, bool* firstChild) {
    if (node.leaf) return nullptr;
    if (node.first && node.first->leaf && node.first->paneId == paneId) {
        *parent = &node;
        *firstChild = true;
        return node.first.get();
    }
    if (node.second && node.second->leaf && node.second->paneId == paneId) {
        *parent = &node;
        *firstChild = false;
        return node.second.get();
    }
    if (node.first && !node.first->leaf) {
        if (Node* found = findLeafWithParent(*node.first, paneId, parent,
                                             firstChild)) {
            return found;
        }
    }
    if (node.second && !node.second->leaf) {
        return findLeafWithParent(*node.second, paneId, parent, firstChild);
    }
    return nullptr;
}

bool PaneTree::findPath(Node& node, int paneId, std::vector<PathStep>& path) {
    if (node.leaf) {
        if (node.paneId != paneId) return false;
        path.push_back({&node, false});
        return true;
    }
    path.push_back({&node, true});
    if (node.first && findPath(*node.first, paneId, path)) return true;
    path.back().firstChild = false;
    if (node.second && findPath(*node.second, paneId, path)) return true;
    path.pop_back();
    return false;
}

const PaneDivider* PaneTree::findDivider(const PaneLayout& layout,
                                         int splitId) {
    for (const PaneDivider& divider : layout.dividers) {
        if (divider.splitId == splitId) return &divider;
    }
    return nullptr;
}

int PaneTree::paneCount() const {
    return root_ ? countLeaves(*root_) : 0;
}

bool PaneTree::contains(int paneId) const {
    return paneId != 0 && root_ && containsPane(*root_, paneId);
}

int PaneTree::firstLeaf() const {
    return root_ ? firstLeafOf(*root_) : 0;
}

bool PaneTree::splitLeaf(int paneId, SplitAxis axis, int newPaneId) {
    if (!root_ || paneId == 0 || newPaneId == 0 || paneId == newPaneId) {
        return false;
    }
    if (contains(newPaneId)) return false;
    Node* leaf = findLeaf(*root_, paneId);
    if (!leaf || !leaf->leaf) return false;

    // Convert the leaf in place: the old leaf becomes the first child so the
    // existing session keeps its pane id and its screen contents.
    auto oldLeaf = std::make_unique<Node>();
    oldLeaf->paneId = paneId;
    auto newLeaf = std::make_unique<Node>();
    newLeaf->paneId = newPaneId;

    leaf->leaf = false;
    leaf->paneId = 0;
    leaf->splitId = nextSplitId_++;
    leaf->axis = axis;
    leaf->ratio = 0.5f;
    leaf->first = std::move(oldLeaf);
    leaf->second = std::move(newLeaf);
    return true;
}

int PaneTree::removeLeaf(int paneId) {
    if (!root_ || paneId == 0) return 0;
    if (root_->leaf) {
        if (root_->paneId != paneId) return 0;
        root_.reset();
        return 0;
    }

    Node* parent = nullptr;
    bool firstChild = false;
    if (!findLeafWithParent(*root_, paneId, &parent, &firstChild)) return 0;
    if (!parent) return 0;

    std::unique_ptr<Node>& sibling =
        firstChild ? parent->second : parent->first;
    if (!sibling) return 0;
    const int next = firstLeafOf(*sibling);

    // Move the sibling out first: assigning the parent from one of its own
    // children would free the node the right-hand side still points into.
    std::unique_ptr<Node> siblingOwned = std::move(sibling);
    Node moved = std::move(*siblingOwned);
    *parent = std::move(moved);
    return next;
}

bool PaneTree::setRatio(int splitId, float ratio) {
    if (!root_) return false;
    Node* split = findSplit(*root_, splitId);
    if (!split) return false;
    split->ratio = std::clamp(ratio, 0.0f, 1.0f);
    return true;
}

void PaneTree::layoutNode(const Node& node, const Rect& rect,
                          const PaneLayoutContext& ctx, PaneLayout& out) {
    const int cellW = std::max(1, ctx.cellW);
    const int cellH = std::max(1, ctx.cellH);

    if (node.leaf) {
        PaneSlot slot;
        slot.paneId = node.paneId;
        const int chrome = std::max(0, ctx.rightChromePx);
        const int textW = std::max(0, rect.w - chrome);
        slot.cols = textW / cellW;
        slot.rows = rect.h > 0 ? rect.h / cellH : 0;
        slot.grid = Rect{rect.x, rect.y, slot.cols * cellW,
                         slot.rows * cellH};
        slot.rect = rect;
        out.panes.push_back(slot);
        return;
    }

    const bool columns = node.axis == SplitAxis::Columns;
    const int cell = columns ? cellW : cellH;
    const int extent = columns ? rect.w : rect.h;
    const int gutter = std::max(0, ctx.gutterPx);
    const int chrome = std::max(0, ctx.rightChromePx);
    // Everything outside the text cells along this axis -- this split's
    // gutter, nested gutters, and every side-by-side pane's chrome lane.
    const PaneSpan nodeSpan = spanOf(node, gutter, chrome);
    const int reserved = columns ? nodeSpan.widthPx : nodeSpan.heightPx;
    const int total = extent > 0 ? std::max(0, extent - reserved) / cell : 0;
    const int minCells =
        columns ? std::max(1, ctx.minCols) : std::max(1, ctx.minRows);

    int firstCells = 0;
    if (total > 0) {
        if (total >= 2 * minCells) {
            const long long wanted = std::llround(
                static_cast<double>(total) * static_cast<double>(node.ratio));
            firstCells = static_cast<int>(std::clamp<long long>(
                wanted, minCells, total - minCells));
        } else {
            // Degenerate: the window is below the minimum (only possible
            // while a platform resize is in flight). Split evenly without
            // pretending the minimum still holds.
            firstCells = total / 2;
        }
    }
    const int secondCells = total - firstCells;

    // Each child's rect carries the pixels its own subtree spends outside its
    // cells, so its recursive call sees an extent that leaves exactly its
    // text cells after subtracting its span.
    const PaneSpan firstSpan =
        node.first ? spanOf(*node.first, gutter, chrome) : PaneSpan{};
    const PaneSpan secondSpan =
        node.second ? spanOf(*node.second, gutter, chrome) : PaneSpan{};
    const int firstReserved =
        columns ? firstSpan.widthPx : firstSpan.heightPx;
    const int secondReserved =
        columns ? secondSpan.widthPx : secondSpan.heightPx;
    int firstExtent =
        firstCells > 0 ? firstCells * cell + firstReserved : 0;
    int secondExtent =
        secondCells > 0 ? secondCells * cell + secondReserved : 0;
    const bool splitVisible = firstCells > 0 && secondCells > 0;
    const int ownGutter = splitVisible ? gutter : 0;
    firstExtent = std::clamp(firstExtent, 0, extent);
    secondExtent =
        std::clamp(secondExtent, 0, extent - firstExtent - ownGutter);

    Rect firstRect = rect;
    Rect secondRect = rect;
    if (columns) {
        firstRect.w = firstExtent;
        secondRect.x = rect.x + firstExtent + ownGutter;
        secondRect.w = secondExtent;
    } else {
        firstRect.h = firstExtent;
        secondRect.y = rect.y + firstExtent + ownGutter;
        secondRect.h = secondExtent;
    }

    if (splitVisible) {
        PaneDivider divider;
        divider.splitId = node.splitId;
        divider.axis = node.axis;
        divider.area = rect;
        divider.firstCells = firstCells;
        divider.secondCells = secondCells;
        divider.totalCells = total;
        divider.firstSpanPx = firstReserved;
        constexpr int kHalfHit = 3;
        if (columns) {
            const int boundary = rect.x + firstExtent;
            const int crossH = std::max(0, rect.h);
            divider.band = Rect{boundary, rect.y, gutter, crossH};
            const int line = boundary + gutter / 2;
            divider.rect = Rect{line, rect.y, 1, crossH};
            int hx = boundary;
            int hw = gutter;
            if (hw < 2 * kHalfHit) {
                hx = line - kHalfHit;
                hw = 2 * kHalfHit;
            }
            const int right = ctx.content.x + ctx.content.w;
            if (hx < ctx.content.x) {
                hw -= ctx.content.x - hx;
                hx = ctx.content.x;
            }
            if (hx + hw > right) hw = right - hx;
            if (hw > 0) divider.hit = Rect{hx, rect.y, hw, crossH};
        } else {
            const int boundary = rect.y + firstExtent;
            const int crossW = std::max(0, rect.w);
            divider.band = Rect{rect.x, boundary, crossW, gutter};
            const int line = boundary + gutter / 2;
            divider.rect = Rect{rect.x, line, crossW, 1};
            int hy = boundary;
            int hh = gutter;
            if (hh < 2 * kHalfHit) {
                hy = line - kHalfHit;
                hh = 2 * kHalfHit;
            }
            const int bottom = ctx.content.y + ctx.content.h;
            if (hy < ctx.content.y) {
                hh -= ctx.content.y - hy;
                hy = ctx.content.y;
            }
            if (hy + hh > bottom) hh = bottom - hy;
            if (hh > 0) divider.hit = Rect{rect.x, hy, crossW, hh};
        }
        out.dividers.push_back(divider);
    }

    if (node.first) layoutNode(*node.first, firstRect, ctx, out);
    if (node.second) layoutNode(*node.second, secondRect, ctx, out);
}

PaneLayout PaneTree::layout(const PaneLayoutContext& ctx) const {
    PaneLayout out;
    if (!root_) return out;
    const int cellW = std::max(1, ctx.cellW);
    const int cellH = std::max(1, ctx.cellH);
    const int gutter = std::max(0, ctx.gutterPx);
    const int chrome = std::max(0, ctx.rightChromePx);
    const PaneSpan span = spanOf(*root_, gutter, chrome);
    out.cellW = cellW;
    out.cellH = cellH;
    out.gutterPx = gutter;
    out.chromePx = chrome;
    out.totalCols = std::max(0, ctx.content.w - span.widthPx) / cellW;
    out.totalRows = std::max(0, ctx.content.h - span.heightPx) / cellH;
    layoutNode(*root_, ctx.content, ctx, out);
    return out;
}

PaneSpan PaneTree::contentSpan(int gutterPx, int chromePx) const {
    if (!root_) return {};
    return spanOf(*root_, std::max(0, gutterPx), std::max(0, chromePx));
}

PaneLayout zoomedPaneLayout(int paneId, const PaneLayoutContext& ctx) {
    PaneLayout out;
    if (paneId == 0) return out;
    const int cellW = std::max(1, ctx.cellW);
    const int cellH = std::max(1, ctx.cellH);
    const int chrome = std::max(0, ctx.rightChromePx);
    // No split gutter: the zoomed pane is the whole content area, so only its
    // own right chrome lane sits outside the text cells.
    const int width = std::max(0, ctx.content.w);
    const int height = std::max(0, ctx.content.h);
    out.cellW = cellW;
    out.cellH = cellH;
    out.gutterPx = std::max(0, ctx.gutterPx);
    out.chromePx = chrome;
    out.totalCols = std::max(0, width - chrome) / cellW;
    out.totalRows = height / cellH;

    PaneSlot slot;
    slot.paneId = paneId;
    slot.rect = Rect{ctx.content.x, ctx.content.y, width, height};
    slot.cols = out.totalCols;
    slot.rows = out.totalRows;
    slot.grid = Rect{slot.rect.x, slot.rect.y, slot.cols * cellW,
                     slot.rows * cellH};
    out.panes.push_back(slot);
    return out;
}

PaneMinSize PaneTree::minSizeOf(const Node& node, int minCols, int minRows) {
    if (node.leaf) {
        return {std::max(1, minCols), std::max(1, minRows)};
    }
    const PaneMinSize a =
        node.first ? minSizeOf(*node.first, minCols, minRows) : PaneMinSize{};
    const PaneMinSize b =
        node.second ? minSizeOf(*node.second, minCols, minRows) : PaneMinSize{};
    if (node.axis == SplitAxis::Columns) {
        return {a.cols + b.cols, std::max(a.rows, b.rows)};
    }
    return {std::max(a.cols, b.cols), a.rows + b.rows};
}

PaneMinSize PaneTree::minSize(int minCols, int minRows) const {
    if (!root_) return {};
    return minSizeOf(*root_, minCols, minRows);
}

bool PaneTree::resizePane(int paneId, PaneDirection dir,
                          const PaneLayoutContext& ctx) {
    if (!root_) return false;
    std::vector<PathStep> path;
    if (!findPath(*root_, paneId, path)) return false;

    const SplitAxis axis = (dir == PaneDirection::Left ||
                            dir == PaneDirection::Right)
                               ? SplitAxis::Columns
                               : SplitAxis::Rows;
    const bool wantFirst =
        dir == PaneDirection::Right || dir == PaneDirection::Down;
    const PaneLayout laidOut = layout(ctx);

    // Walk from the leaf's parent upward: the nearest ancestor whose divider
    // is the focused pane's edge in this direction is the one to move.
    for (std::size_t i = path.size(); i-- > 0;) {
        if (i + 1 >= path.size()) continue;  // the leaf itself
        Node& node = *path[i].node;
        if (node.leaf || node.axis != axis) continue;
        if (path[i].firstChild != wantFirst) continue;

        const PaneDivider* divider = findDivider(laidOut, node.splitId);
        if (!divider) return false;
        const int minCells =
            axis == SplitAxis::Columns ? std::max(1, ctx.minCols)
                                       : std::max(1, ctx.minRows);
        if (divider->totalCells < 2 * minCells) return false;

        int first = divider->firstCells;
        if (wantFirst) {
            if (divider->secondCells <= minCells) return false;
            ++first;
        } else {
            if (divider->firstCells <= minCells) return false;
            --first;
        }
        first = std::clamp(first, minCells, divider->totalCells - minCells);
        node.ratio = static_cast<float>(first) /
                     static_cast<float>(divider->totalCells);
        return true;
    }
    return false;
}

bool PaneTree::dragDivider(int splitId, int pointer,
                           const PaneLayoutContext& ctx) {
    if (!root_) return false;
    Node* split = findSplit(*root_, splitId);
    if (!split) return false;

    const PaneLayout laidOut = layout(ctx);
    const PaneDivider* divider = findDivider(laidOut, splitId);
    if (!divider) return false;

    const bool columns = divider->axis == SplitAxis::Columns;
    const int cell = columns ? std::max(1, ctx.cellW) : std::max(1, ctx.cellH);
    const int origin = columns ? divider->area.x : divider->area.y;
    const int minCells =
        columns ? std::max(1, ctx.minCols) : std::max(1, ctx.minRows);
    if (divider->totalCells < 2 * minCells) return false;

    // The divider sits after the first child's whole area: its text cells,
    // then that subtree's chrome/gutter pixels, then half the split gutter.
    // Map the pointer to the cell boundary that puts the line under it.
    const int gutter = std::max(0, ctx.gutterPx);
    const long long first = std::llround(
        static_cast<double>(pointer - origin - divider->firstSpanPx -
                            gutter / 2) /
        static_cast<double>(cell));
    const int clamped = static_cast<int>(std::clamp<long long>(
        first, minCells, divider->totalCells - minCells));
    const float ratio =
        static_cast<float>(clamped) / static_cast<float>(divider->totalCells);
    if (std::abs(split->ratio - ratio) < 1e-6f) return false;
    split->ratio = ratio;
    return true;
}

int focusNeighbor(const PaneLayout& layout, int paneId, PaneDirection dir) {
    const PaneSlot* focus = nullptr;
    for (const PaneSlot& slot : layout.panes) {
        if (slot.paneId == paneId) {
            focus = &slot;
            break;
        }
    }
    if (!focus) return 0;

    const int focusRight = focus->rect.x + focus->rect.w;
    const int focusBottom = focus->rect.y + focus->rect.h;
    int best = 0;
    long long bestGap = 0;
    long long bestOverlap = 0;

    for (const PaneSlot& slot : layout.panes) {
        if (slot.paneId == paneId) continue;
        const int slotRight = slot.rect.x + slot.rect.w;
        const int slotBottom = slot.rect.y + slot.rect.h;
        long long gap = 0;
        long long overlap = 0;
        switch (dir) {
            case PaneDirection::Left:
                if (slotRight > focus->rect.x) continue;
                gap = static_cast<long long>(focus->rect.x) - slotRight;
                overlap = static_cast<long long>(
                              std::min(focusBottom, slotBottom)) -
                          std::max(focus->rect.y, slot.rect.y);
                break;
            case PaneDirection::Right:
                if (slot.rect.x < focusRight) continue;
                gap = static_cast<long long>(slot.rect.x) - focusRight;
                overlap = static_cast<long long>(
                              std::min(focusBottom, slotBottom)) -
                          std::max(focus->rect.y, slot.rect.y);
                break;
            case PaneDirection::Up:
                if (slotBottom > focus->rect.y) continue;
                gap = static_cast<long long>(focus->rect.y) - slotBottom;
                overlap = static_cast<long long>(
                              std::min(focusRight, slotRight)) -
                          std::max(focus->rect.x, slot.rect.x);
                break;
            case PaneDirection::Down:
                if (slot.rect.y < focusBottom) continue;
                gap = static_cast<long long>(slot.rect.y) - focusBottom;
                overlap = static_cast<long long>(
                              std::min(focusRight, slotRight)) -
                          std::max(focus->rect.x, slot.rect.x);
                break;
        }
        if (overlap <= 0) continue;
        if (best == 0 || gap < bestGap ||
            (gap == bestGap && overlap > bestOverlap)) {
            best = slot.paneId;
            bestGap = gap;
            bestOverlap = overlap;
        }
    }
    return best;
}

PaneSplitPreview splitPreview(const PaneLayout& layout, int paneId,
                              SplitAxis axis, int minCols, int minRows) {
    for (const PaneSlot& slot : layout.panes) {
        if (slot.paneId != paneId) continue;
        const int minCells =
            axis == SplitAxis::Columns ? std::max(1, minCols)
                                       : std::max(1, minRows);
        // The new split reserves one gutter and one chrome lane per child
        // inside the leaf, so its two text grids share the rest.
        const int cell = axis == SplitAxis::Columns
                             ? std::max(1, layout.cellW)
                             : std::max(1, layout.cellH);
        const int gutter = std::max(0, layout.gutterPx);
        const int chrome = std::max(0, layout.chromePx);
        const int reserved =
            gutter + (axis == SplitAxis::Columns ? 2 * chrome : 0);
        const int extent =
            axis == SplitAxis::Columns ? slot.rect.w : slot.rect.h;
        const int total =
            extent > 0 ? std::max(0, extent - reserved) / cell : 0;
        if (total < 2 * minCells) return {};
        const long long wanted = std::llround(
            static_cast<double>(total) * 0.5);
        const int first = static_cast<int>(std::clamp<long long>(
            wanted, minCells, total - minCells));
        if (axis == SplitAxis::Columns) {
            return {true, total - first, slot.rows};
        }
        return {true, slot.cols, total - first};
    }
    return {};
}

PaneBorderRects paneBorderRects(const Rect& pane) {
    return PaneBorderRects{
        Rect{pane.x - 1, pane.y, 1, pane.h},
        Rect{pane.x, pane.y - 1, pane.w, 1},
        Rect{pane.x + pane.w, pane.y, 1, pane.h},
        Rect{pane.x, pane.y + pane.h, pane.w, 1},
    };
}

int paneAt(const PaneLayout& layout, int x, int y) {
    for (const PaneSlot& slot : layout.panes) {
        if (x >= slot.rect.x && x < slot.rect.x + slot.rect.w &&
            y >= slot.rect.y && y < slot.rect.y + slot.rect.h) {
            return slot.paneId;
        }
    }
    return 0;
}

const PaneDivider* dividerAt(const PaneLayout& layout, int x, int y) {
    for (const PaneDivider& divider : layout.dividers) {
        if (divider.hit.w <= 0 || divider.hit.h <= 0) continue;
        if (x >= divider.hit.x && x < divider.hit.x + divider.hit.w &&
            y >= divider.hit.y && y < divider.hit.y + divider.hit.h) {
            return &divider;
        }
    }
    return nullptr;
}

}  // namespace pt
