// Glyph rasterisation interface. FreeType on both platforms for v1; a
// CoreText-backed provider can be added later behind the same interface.
//
// The provider owns a fallback chain: text is looked up per codepoint across
// the primary monospace face and the platform CJK/symbol/emoji faces. Monospace
// metrics always come from the primary face.
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "core/Result.h"
#include "render/FontSpec.h"

namespace pt {

struct GlyphBitmap {
    int w = 0;
    int h = 0;
    int bearingX = 0;
    int bearingY = 0;
    int advance = 0;

    // One of the two buffers below is filled.
    bool color = false;           // rgba is valid; pixels is empty
    std::vector<uint8_t> pixels;  // A8 coverage, pitch = w
    std::vector<uint8_t> rgba;    // straight-alpha RGBA8888, pitch = w * 4
};

// One glyph of a shaped grapheme cluster. Offsets and advances are in logical
// pixels relative to the cluster origin; y grows upwards (HarfBuzz's
// convention), so a caller drawing in top-left coordinates places the glyph at
// (left + xOffset, baseline - yOffset).
struct ShapedGlyph {
    uint32_t glyph = 0;
    float xOffset = 0.0f;
    float yOffset = 0.0f;
    float xAdvance = 0.0f;
    float yAdvance = 0.0f;
};

class FontProvider {
public:
    FontProvider();
    ~FontProvider();

    FontProvider(const FontProvider&) = delete;
    FontProvider& operator=(const FontProvider&) = delete;

    // Builds the primary face and the fallback chain. The error message names
    // the requested path (or says no system monospace font was found) so the
    // caller can log it verbatim.
    Result<void> init(const FontSpec& spec);
    void shutdown();

    // Re-applies the pixel size to the already loaded faces.
    Result<void> setSize(int px);

    int cellWidth() const;
    int cellHeight() const;
    // Logical pixels from the top of the cell to the glyph baseline.
    float ascent() const;
    int pxSize() const;

    bool hasGlyph(uint32_t cp) const;
    uint32_t glyphIndex(uint32_t cp) const;

    // Renders a glyph at the spec's raster scale. style bits: 1 = bold,
    // 2 = italic. Bitmap dimensions and bearings are in device pixels (the
    // caller divides by the raster scale to place them). maxWidthPx and
    // maxHeightPx are logical: glyphs larger than that (e.g. fixed-size colour
    // emoji, or a full-width fallback glyph in a narrow cell) are scaled down.
    bool rasterize(uint32_t cp, uint32_t style, int maxWidthPx, int maxHeightPx,
                   GlyphBitmap* out) const;

    // Renders a glyph by its font-specific index. `baseCp` and `style` select
    // the face exactly as rasterize() would for the cluster's base codepoint,
    // so a glyph id from shapeCluster() always lands on the face that produced
    // it. Returns false when the base has no face or the glyph is empty.
    bool rasterizeGlyphIndex(uint32_t baseCp, uint32_t glyph, uint32_t style,
                             int maxWidthPx, int maxHeightPx,
                             GlyphBitmap* out) const;

    // Shapes one grapheme cluster (base codepoint first, then combining marks /
    // ZWJ parts) with HarfBuzz and the face that supplies the base. Positions
    // are converted to logical pixels. Returns false when HarfBuzz is not
    // compiled in (POPTERM_HAVE_HARFBUZZ), when no face has the base, or when
    // shaping produced no glyphs; the caller then layers the codepoints with
    // FreeType instead. `out` is cleared on failure.
    bool shapeCluster(std::span<const uint32_t> cps, uint32_t style,
                      std::vector<ShapedGlyph>* out) const;

    // True when this build links HarfBuzz, so callers and tests can report
    // which path is active.
    static bool shapingAvailable();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
