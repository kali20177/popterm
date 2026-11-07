// Paints the inline context menu: shadow, panel, border and the fixed rows.
//
// The panel rectangle and hovered row come from InputRouter; this painter only
// adds geometry. Rows a height-clamped panel cuts off are skipped via
// visibleMenuRows(), shared with the headless tests.
#pragma once

#include "core/Types.h"
#include "render/Painter.h"

namespace pt {

class TextPainter;

class MenuPainter {
public:
    MenuPainter(TextPainter& text, const Theme& theme);

    void paint(QuadBatch& batch, const MenuOverlay& menu) const;

private:
    TextPainter& text_;
    const Theme& theme_;
};

}  // namespace pt
