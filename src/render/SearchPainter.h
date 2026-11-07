// Paints the in-grid search bar: shadow, panel, query text and the n/m
// counter.
//
// The panel rectangle comes from SearchOverlay::rect: App derives it from
// GridGeometry::searchBarRect, so this painter only adds chrome and text and
// never makes layout decisions. Drawn above the grid and below the context
// menu.
#pragma once

#include "core/Types.h"
#include "render/Painter.h"

namespace pt {

class TextPainter;

class SearchPainter {
public:
    SearchPainter(TextPainter& text, const Theme& theme);

    void paint(QuadBatch& batch, const SearchOverlay& overlay) const;

private:
    TextPainter& text_;
    const Theme& theme_;
};

}  // namespace pt
