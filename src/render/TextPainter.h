// Glyph cache and text runs: FreeType rasterisation -> A8 atlas -> batch quads.
//
// Owns the FontProvider, the GlyphAtlas and the per-codepoint sprite cache, but
// not the SDL texture: Renderer creates, grows and destroys that and hands it
// in, so the SDL resource stays with its owner. The atlas only wraps the
// texture.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include <SDL3/SDL.h>

#include "core/Result.h"
#include "render/FontSpec.h"
#include "render/Painter.h"

namespace pt {

class TextPainter {
public:
    TextPainter();
    ~TextPainter();

    TextPainter(const TextPainter&) = delete;
    TextPainter& operator=(const TextPainter&) = delete;

    // atlasTexture is owned by the caller and must outlive this painter.
    Result<void> init(SDL_Texture* atlasTexture, int atlasSize,
                      const FontSpec& font);
    // Re-attaches to a (possibly recreated) texture and rebuilds the font.
    Result<void> setFont(SDL_Texture* atlasTexture, int atlasSize,
                         const FontSpec& font);
    // Drops the atlas reference before the caller destroys its texture.
    void detachAtlas();
    void shutdown();

    // Frame protocol used by Renderer::draw. beginFrame() clears a previous
    // overflow flag. When a glyph does not fit, atlasOverflowed() becomes true
    // and the painter stops inserting until rebindAtlas(); the caller discards
    // the frame, grows or resets the texture, and redraws it from scratch.
    void beginFrame();
    bool atlasOverflowed() const;
    // Re-attaches to a texture of the given edge length, drops every cached
    // glyph and cluster rect, clears the overflow flag, and re-seeds the white
    // texel. The font and its metrics stay as they are.
    Result<void> rebindAtlas(SDL_Texture* atlasTexture, int atlasSize);

    int atlasSize() const;
    std::size_t glyphCacheSize() const;
    std::size_t clusterCacheSize() const;

    // Upper bounds on the per-painter side caches. The glyph cache evicts the
    // least recently used entry; the cluster cache drops all entries once it
    // is full (clusters are cheap to rebuild from the glyph cache).
    static constexpr std::size_t kMaxGlyphCacheEntries = 2048;
    static constexpr std::size_t kMaxClusterCacheEntries = 1024;

    // Trims spare cache scratch/bucket capacity while keeping cached glyphs
    // so the next show does not have to re-rasterise visible text.
    void releaseIdleMemory();

    int cellWidth(TextSize size = TextSize::Normal) const;
    int cellHeight(TextSize size = TextSize::Normal) const;
    // Logical pixels from the top of a cell to the glyph baseline.
    float ascent(TextSize size = TextSize::Normal) const;

    // Backing pixels per logical pixel for glyph quad snapping. A non-positive
    // scale disables snapping (logical coordinates pass through unchanged).
    void setPixelScale(float scaleX, float scaleY);

    // Where solid quads sample the atlas. Changes when the atlas re-packs.
    const AtlasRect& white() const;
    // Monotonic counter incremented whenever the atlas texture, its white
    // texel or any cached glyph rectangle becomes invalid (font change,
    // detach, atlas re-pack). Cached geometry keys on this value.
    uint64_t atlasGeneration() const;

    // Places a rasterised glyph so its baseline sits at `baseline` (logical
    // pixels). style bits: 1 = bold, 2 = italic. `size` selects the normal
    // face or the smaller derived variant sharing the same atlas. When
    // `clipLeft` is set, the part of the glyph left of it is trimmed from the
    // quad (texture coordinates included), not shifted right.
    void addGlyph(QuadBatch& batch, float left, float baseline, uint32_t cp,
                  uint32_t style, int spanPx, const SDL_FColor& color,
                  TextSize size = TextSize::Normal,
                  float clipLeft = -1.0e9f);

    // Paints one grapheme cluster: `cps` holds the base codepoint followed by
    // its combining marks / ZWJ codepoints (as ScreenView::cellCluster()
    // returns them), laid out inside a `spanPx`-wide cell. With HarfBuzz
    // compiled in the cluster is shaped as a unit and the resulting glyphs are
    // placed from the shaping positions; otherwise (or when the face has none
    // of the codepoints) the base is drawn with its own bearings and every
    // zero-width mark is layered on the cell origin, which is what FreeType's
    // negative-bearing zero-advance marks are designed for.
    //
    // Results are cached per codepoint sequence + style + span + size, so "e"
    // plus U+0301 never shares an entry with "e" plus U+0308 or with plain "e",
    // and the small variant never reuses a normal-size sprite.
    void addCluster(QuadBatch& batch, float left, float baseline,
                    std::span<const uint32_t> cps, uint32_t style, int spanPx,
                    const SDL_FColor& color, TextSize size = TextSize::Normal,
                    float clipLeft = -1.0e9f);

    // Paints `utf8` left-aligned at `baseline`, clipped to `rightLimit` with
    // an ellipsis. Shared by tab labels and menu rows. Cells that end at or
    // before `clipLeft` are skipped, and a glyph that straddles the edge is
    // trimmed at the boundary, so a horizontally scrolled tab label cannot
    // paint over the strip edge. `size` selects the small derived variant
    // (with its own cell width, metrics and glyph cache keys).
    void drawText(QuadBatch& batch, const std::string& utf8, float left,
                  float baseline, float rightLimit, const SDL_FColor& color,
                  TextSize size = TextSize::Normal,
                  float clipLeft = -1.0e9f);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
