// Paints the marker rail's hover preview: the command text folded to a few
// lines plus a status line, on the shared floating-panel chrome.
//
// The overlay value type lives in core/Rail.h next to MarkerRailOverlay; App
// assembles it frame-locally from the hovered dash (the command text is
// re-extracted every frame, so nothing here outlives the engine state). The
// panel reuses MenuPainter / SearchPainter's chrome vocabulary: QuadBatch::
// addPanel (shadow + opaque panel + border) and the TextPainter glyph
// pipeline. Drawn topmost, after the context menu.
#pragma once

#include "core/Rail.h"
#include "render/Painter.h"

namespace pt {

class TextPainter;

class RailTooltipPainter {
public:
    RailTooltipPainter(TextPainter& text, const Theme& theme);

    void paint(QuadBatch& batch, const RailTooltip& tooltip) const;

private:
    TextPainter& text_;
    const Theme& theme_;
};

}  // namespace pt
