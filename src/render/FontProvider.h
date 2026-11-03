// Glyph rasterisation interface. FreeType on both platforms for v1; a
// CoreText-backed provider can be added later behind the same interface.
//
// The provider owns a fallback chain: text is looked up per codepoint across
// the primary monospace face and the platform CJK/symbol/emoji faces. Monospace
// metrics always come from the primary face.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "render/Renderer.h"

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

class FontProvider {
public:
    FontProvider();
    ~FontProvider();

    FontProvider(const FontProvider&) = delete;
    FontProvider& operator=(const FontProvider&) = delete;

    bool init(const FontSpec& spec, std::string* err);
    void shutdown();

    bool setSize(int px, std::string* err);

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

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
