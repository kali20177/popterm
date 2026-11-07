// Paints the terminal grid: base fill, background runs, selection, cell glyphs
// and decorations, IME preedit and the cursor.
//
// Split from the Renderer so each layer owns one part of the frame; the draw
// order (base -> runs -> selection -> glyphs -> preedit -> cursor -> images ->
// tab bar -> menu) is orchestrated by Renderer, which keeps it
// pixel-identical.
#pragma once

#include "core/GridGeometry.h"
#include "render/Painter.h"

namespace pt {

class TextPainter;

class GridPainter {
public:
    GridPainter(TextPainter& text, const Theme& theme);

    // Opaque base layer so areas outside the grid never keep stale pixels.
    // Drawn before every other layer.
    void paintBase(SDL_Renderer* renderer, const FrameScene& scene) const;

    // Everything inside the grid. The strip and the menu are painted after it
    // (and after the image layer), so overlays always sit on top; the strip
    // and the grid never overlap anyway.
    void paint(QuadBatch& batch, const FrameScene& scene,
               const GridGeometry& grid) const;

private:
    TextPainter& text_;
    const Theme& theme_;
};

}  // namespace pt
