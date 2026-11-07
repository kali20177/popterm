// Paints the scrollback scrollbar: a subtle full-height track and the thumb.
//
// Geometry comes from ScrollbarOverlay, which App derives from
// GridGeometry::scrollbarRect + computeScrollbar(); the painter only adds the
// theme colours and the horizontal inset. Drawn above the grid, images and the
// search panel, below the context menu.
#pragma once

#include "core/Scrollbar.h"
#include "render/Painter.h"

namespace pt {

class ScrollbarPainter {
public:
    explicit ScrollbarPainter(const Theme& theme);

    void paint(QuadBatch& batch, const ScrollbarOverlay& overlay) const;

private:
    const Theme& theme_;
};

}  // namespace pt
