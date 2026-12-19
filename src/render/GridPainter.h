// Paints the terminal grid: base fill, background runs, selection, cell glyphs
// and decorations, IME preedit and the cursor.
//
// Split from the Renderer so each layer owns one part of the frame; the draw
// order (base -> runs -> selection -> glyphs -> preedit -> cursor -> images ->
// tab bar -> menu) is orchestrated by Renderer, which keeps it
// pixel-identical.
#pragma once

#include <cstdint>
#include <vector>

#include "core/GridGeometry.h"
#include "core/PixelDensity.h"
#include "render/Painter.h"

namespace pt {

class TextPainter;

// One pane's grid as scale-independent drawing commands. Colors and glyph
// clusters are resolved once while scanning the screen; replay applies the
// current pixel snap, so a window-size animation that changes the backing
// scale can reuse the command list without re-scanning cells.
struct GridPaintPlan {
    struct Op {
        enum class Kind : uint8_t { Run, Rule, Glyph, Cursor };
        Kind kind = Kind::Run;
        int row = 0;
        int col = 0;
        // Run/Rule: exclusive end column. Glyph/Cursor: span in columns.
        int end = 0;
        int thickness = 0;  // Rule: snapped pixel strength (1 or 2)
        int shape = 1;      // Cursor: 1 block, 2 underline, 3 bar
        uint32_t cp = 0;
        uint32_t style = 0;  // 1 bold, 2 italic
        SDL_FColor color{};
        SDL_FColor ink{};    // Cursor block glyph ink
        float yOffset = 0.0f;  // Rule: logical offset below the row top
        std::vector<uint32_t> cluster;
    };

    std::vector<Op> ops;

    void clear() { ops.clear(); }
};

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

    // Builds the scale-independent command list for one pane. Clears `out`
    // first, keeping its vector storage for repeated calls.
    void buildPlan(const PaneScene& pane, bool windowFocused,
                   GridPaintPlan& out) const;

    // Replays a built plan with the current pixel snap and grid geometry.
    void paintPlan(QuadBatch& batch, const GridPaintPlan& plan,
                   const GridGeometry& grid, const PixelSnap& snap) const;

private:
    TextPainter& text_;
    const Theme& theme_;
};

}  // namespace pt
