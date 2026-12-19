// Paints the terminal grid: base fill, background runs, selection, cell glyphs
// and decorations, IME preedit and the cursor.
//
// Split from the Renderer so each layer owns one part of the frame; the draw
// order (base -> runs -> selection -> glyphs -> preedit -> cursor -> images ->
// tab bar -> menu) is orchestrated by Renderer, which keeps it
// pixel-identical.
#pragma once

#include "core/GridGeometry.h"
#include "core/PixelDensity.h"
#include "render/Painter.h"

namespace pt {

class TextPainter;

class GridPainter {
public:
    GridPainter(TextPainter& text, const Theme& theme);

    // Opaque base layer so areas outside the grid never keep stale pixels.
    // Drawn before every other layer.
    void paintBase(SDL_Renderer* renderer, const FrameScene& scene) const;

    // Everything inside one pane's grid. The renderer clips to the pane rect
    // before calling this and paints the tab strip/menu/chrome after it, so
    // overlays always sit on top. `windowFocused` gates the cursor: a pane
    // cursor is only drawn when its pane owns focus and the window is focused.
    void paint(QuadBatch& batch, const PaneScene& pane,
               const GridGeometry& grid, bool windowFocused,
               const PixelSnap& snap) const;

private:
    TextPainter& text_;
    const Theme& theme_;
};

}  // namespace pt
