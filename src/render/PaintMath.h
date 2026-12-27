// Pure painting arithmetic shared by the painters and their headless tests.
//
// No SDL and no window: these are UTF-8, pixel-budget and corner-mask rules
// only. Keeping them here means label truncation, menu-row clipping and the
// rounded-window mask can be asserted without a renderer, while the painters
// and Renderer consume the exact same functions.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "core/Types.h"

namespace pt {

// How a label fits into a pixel budget.
struct LabelFit {
    // Bytes of the prefix that fits. Only meaningful when `draw` is true.
    size_t bytes = 0;
    // The text is longer than the prefix: an ellipsis must follow it. One
    // cell is reserved before refitting, so the ellipsis always fits.
    bool truncated = false;
    // False when the budget cannot hold even one cell (or the text is empty):
    // drawing an ellipsis alone would spill over the reserved close area, so
    // the caller draws nothing.
    bool draw = false;
};

// Fits `utf8` into `maxWidth` logical pixels using `cellWidth`-wide cells.
// Wide (CJK) codepoints count as two cells; control and combining codepoints
// take no room. When the text does not fit, the returned prefix leaves one
// cell free for the ellipsis.
//
// A zero-width codepoint is always consumed together with the cell-wide
// codepoint before it, so a base plus its combining marks is never split
// across the truncation boundary: the prefix either contains the cluster or
// none of it.
LabelFit fitLabel(const std::string& utf8, int cellWidth, int maxWidth);

// Cache key for a shaped grapheme cluster: the whole codepoint sequence plus
// the style bits, the cell span and the text size variant. Keying on the base
// codepoint alone would make "e" + U+0301 share an entry with "e" + U+0308
// (and with plain "e"), so clusters with the same base but different marks
// never collide; the variant keeps a small-variant cluster from reusing a
// normal-size sprite.
uint64_t clusterKey(std::span<const uint32_t> cps, uint32_t style, int spanPx,
                    uint32_t variant = 0);

// Horizontal placement of one glyph under a left clip edge.
struct GlyphClip {
    // False when the glyph's whole span lies at or left of `clipLeft`, or when
    // it has no width.
    bool draw = false;
    // Visible left edge. Clamped to `clipLeft` when the glyph straddles it, so
    // nothing paints into the clipped area. With the default unclipped call (a
    // very negative clipLeft) this is the input origin.
    float left = 0.0f;
    // Logical pixels trimmed off the glyph's left edge. The caller applies the
    // same fraction to the texture coordinates, so the visible part stays put
    // instead of being shifted right by the clamp.
    float cut = 0.0f;
};

// Applies a left clip edge to a glyph of width `advance` starting at `left`.
// A truncated label scrolled under the tab strip uses this to drop glyphs that
// are fully hidden and to keep a partially visible one inside the viewport.
GlyphClip clipGlyphLeft(float left, float advance, float clipLeft);

// Number of leading menu rows fully inside a panel of `panelHeight` pixels.
// Row i starts at `padding + i * itemHeight` below the panel top; a row that a
// height-clamped panel cuts off is not drawn at all.
int visibleMenuRows(int panelHeight, int itemHeight, int padding, int rowCount);

// Window corner radius clamped to fit the shorter side of the window.
// Non-positive radii or degenerate window sizes disable the mask.
int effectiveCornerRadius(int windowW, int windowH, int radiusPx);

// 4x4-supersampled coverage (0..255) for pixel (x, y) of a square corner mask
// of side `size`. Corners are 0=top-left, 1=top-right, 2=bottom-left,
// 3=bottom-right; the tile holds the quarter circle at the outer corner.
uint8_t cornerMaskCoverage(int corner, int size, int x, int y);

// Intersection of two logical-coordinate rectangles. A disjoint or
// zero-size pair returns an empty rect (w or h is 0) at the clipped origin.
Rect intersectRect(const Rect& a, const Rect& b);

// Viewport for the slide animation in logical window coordinates. The scene
// is `logicalW` x `logicalH`; a fractional offset shifts the viewport by a
// fraction of that logical size, never by the backing pixel output size.
Rect slideViewportRect(float slideX, float slideY, int logicalW,
                       int logicalH);

// SDL render viewport used with SDL_SetRenderScale(scaleX, scaleY) to draw
// the whole logical scene scaled around the centre of the same logical window.
// SDL also scales the viewport rect, so its width/height stay logicalW/logicalH
// while its origin moves inward by half the inset divided by the scale.
Rect centeredScaleViewportRect(float scaleX, float scaleY, int logicalW,
                               int logicalH);

// How the configured window opacity reaches the frame. Native window alpha
// (SDL_SetWindowOpacity) applies it once in the compositor, so the renderer's
// final pass must stay neutral. Without native alpha, the final multiply pass
// applies the configured opacity once to the whole finished frame.
struct WindowOpacityPlan {
    bool rendererPass = false;
    float opacity = 1.0f;  // frame alpha when rendererPass is true
};

WindowOpacityPlan windowOpacityPlan(bool nativeWindowAlpha,
                                    float configuredOpacity);

// Whether any scene content (terminal grids, chrome, images) can contribute
// visible pixels before the final window-opacity pass. False when the frame
// is wholly transparent (opacity <= 0), the wipe clip has no width
// (reveal <= 0), the slide viewport is fully off the logical window
// (|slideX| >= 1 or |slideY| >= 1), the opaque content cover hides the scene
// (contentCover >= 1), or an opaque CRT placeholder covers it
// (crtCover >= 1). Callers draw only the base background on such a frame.
bool sceneContentVisible(float opacity, float reveal, float slideX,
                         float slideY, float contentCover, float crtCover);

}  // namespace pt
