// Glyph rasterisation, atlas packing, UTF-8 text runs and grapheme clusters.
#include "render/TextPainter.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <list>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/Log.h"
#include "core/Memory.h"
#include "core/PixelDensity.h"
#include "core/Types.h"
#include "render/FontProvider.h"
#include "render/GlyphAtlas.h"
#include "render/PaintMath.h"

namespace pt {

namespace {

// Glyph-index cache keys live in their own namespace, so a codepoint entry
// (cp << 10 | style << 8 | span) can never collide with one.
constexpr uint64_t kGlyphIndexKeyFlag = 1ull << 63;

// Zero-width joiner: part of a cluster, but it has no glyph of its own and
// must not be rendered on its own.
constexpr uint32_t kZeroWidthJoiner = 0x200Du;

}  // namespace

struct TextPainter::Impl {
    struct CachedGlyph {
        AtlasRect rect;
        int w = 0;
        int h = 0;
        int bx = 0;
        int by = 0;
        int advance = 0;  // device pixels
        bool valid = false;
        bool color = false;
    };

    struct CachedCluster {
        struct Piece {
            CachedGlyph glyph;
            // Logical-pixel offset from the cluster origin. `dy` points up, so
            // the draw position is baseline - dy (HarfBuzz's y axis).
            float dx = 0.0f;
            float dy = 0.0f;
        };
        std::vector<Piece> pieces;
    };

    struct GlyphCacheEntry {
        CachedGlyph glyph;
        std::list<uint64_t>::iterator lru;
    };

    FontProvider font;
    FontSpec spec;  // base spec for the derived small size variant
    // The small variant opens its own faces lazily from `spec` at
    // smallTextPx(); a failed open falls back to the normal faces so drawing
    // never breaks.
    std::unique_ptr<FontProvider> smallFont;
    bool smallFontTried = false;
    GlyphAtlas atlas;
    int atlasSize = 0;
    float rasterScale = 1.0f;
    float pixelScaleX = 0.0f;
    float pixelScaleY = 0.0f;
    AtlasRect white;
    // Bounded LRU over atlas rects. Pixels of evicted entries stay in the
    // atlas until the next re-pack, so cluster entries that still hold a copy
    // of the old rect remain valid.
    std::unordered_map<uint64_t, GlyphCacheEntry> cache;
    std::list<uint64_t> glyphLru;  // most recently used at the front
    // Incremented whenever cached glyph rects or the white texel move.
    uint64_t atlasRevision = 0;
    // Shaped / layered clusters keyed by clusterKey(cps, style, span). Always
    // cleared together with `cache`: a re-pack moves every atlas rect.
    std::unordered_map<uint64_t, CachedCluster> clusterCache;
    // Reused by the shaping path; one buffer per TextPainter, not per cluster.
    std::vector<ShapedGlyph> shapeScratch;
    // Set when an insertion failed because the texture was full. While set,
    // the frame is doomed and further glyphs are skipped; Renderer grows or
    // resets the atlas and redraws after rebindAtlas().
    bool overflowed = false;

    ~Impl() { shutdown(); }

    void clearGlyphCache() {
        cache.clear();
        glyphLru.clear();
    }

    void shutdown() {
        atlas.shutdown();
        font.shutdown();
        smallFont.reset();
        smallFontTried = false;
        spec = FontSpec{};
        atlasSize = 0;
        clearGlyphCache();
        clusterCache.clear();
        white = AtlasRect{};
        overflowed = false;
        ++atlasRevision;
    }

    FontProvider* ensureSmallFont() {
        if (smallFont) return smallFont.get();
        if (smallFontTried) return nullptr;
        smallFontTried = true;
        const int smallPx = smallTextPx(spec.px);
        if (smallPx <= 0 || smallPx >= spec.px) return nullptr;
        FontSpec small = spec;
        small.px = smallPx;
        auto provider = std::make_unique<FontProvider>();
        if (auto init = provider->init(small); !init) {
            logWarn("font: small text faces unavailable: {}",
                    init.error().message.c_str());
            return nullptr;
        }
        smallFont = std::move(provider);
        return smallFont.get();
    }

    FontProvider& fontFor(TextSize size) {
        if (size == TextSize::Small) {
            if (FontProvider* small = ensureSmallFont()) return *small;
        }
        return font;
    }

    static uint32_t variantOf(TextSize size) {
        return size == TextSize::Small ? 1u : 0u;
    }

    void detachAtlas() {
        atlas.shutdown();
        clearGlyphCache();
        clusterCache.clear();
        white = AtlasRect{};
        overflowed = false;
        ++atlasRevision;
    }

    bool insertWhiteTexel() {
        uint8_t alpha = 255;
        white = AtlasRect{};
        if (atlas.insert(1, 1, &alpha, 1, &white)) return true;
        white = AtlasRect{};
        return false;
    }

    void storeGlyph(uint64_t key, const CachedGlyph& glyph) {
        while (cache.size() >= kMaxGlyphCacheEntries) {
            if (glyphLru.empty()) {
                cache.clear();
                break;
            }
            const uint64_t oldest = glyphLru.back();
            glyphLru.pop_back();
            cache.erase(oldest);
        }
        const auto pos = glyphLru.insert(glyphLru.begin(), key);
        cache.emplace(key, GlyphCacheEntry{glyph, pos});
    }

    // Shared cache + pack path for codepoint and glyph-index rasterisation.
    // `load` fills a GlyphBitmap and reports whether it produced one.
    template <typename Load>
    bool cacheGlyph(uint64_t key, Load&& load, CachedGlyph* out) {
        const auto it = cache.find(key);
        if (it != cache.end()) {
            glyphLru.splice(glyphLru.begin(), glyphLru, it->second.lru);
            *out = it->second.glyph;
            return it->second.glyph.valid;
        }
        if (overflowed) {
            *out = CachedGlyph{};
            return false;
        }

        CachedGlyph glyph;
        GlyphBitmap bitmap;
        if (std::forward<Load>(load)(&bitmap)) {
            glyph.w = bitmap.w;
            glyph.h = bitmap.h;
            glyph.bx = bitmap.bearingX;
            glyph.by = bitmap.bearingY;
            glyph.advance = bitmap.advance;
            glyph.color = bitmap.color;
            if (bitmap.w > 0 && bitmap.h > 0) {
                const bool inserted =
                    bitmap.color
                        ? atlas.insertRGBA(bitmap.w, bitmap.h,
                                           bitmap.rgba.data(), bitmap.w * 4,
                                           &glyph.rect)
                        : atlas.insert(bitmap.w, bitmap.h,
                                       bitmap.pixels.data(), bitmap.w,
                                       &glyph.rect);
                if (!inserted) {
                    // The caller discards this frame, grows or resets the
                    // texture, and redraws from scratch.
                    overflowed = true;
                    *out = CachedGlyph{};
                    return false;
                }
            }
            glyph.valid = glyph.rect.valid();
        }

        storeGlyph(key, glyph);
        *out = glyph;
        return glyph.valid;
    }

    // Returns whether the glyph can be drawn.
    bool getGlyph(TextSize size, uint32_t cp, uint32_t style, int spanPx,
                  CachedGlyph* out) {
        // The sprite depends on the cell span: a fallback glyph that is too
        // wide for its cell is scaled to fit, so width-1 and width-2 uses of
        // the same codepoint need separate entries. The size variant sits in
        // bit 10, above the style bits and below the shifted codepoint, so
        // the two sizes never share a sprite.
        const uint64_t key = (static_cast<uint64_t>(cp) << 11) |
                             (static_cast<uint64_t>(variantOf(size)) << 10) |
                             (static_cast<uint64_t>(style & 3u) << 8) |
                             static_cast<uint64_t>(spanPx & 0xFF);
        FontProvider& provider = fontFor(size);
        return cacheGlyph(
            key,
            [&](GlyphBitmap* bitmap) {
                return provider.rasterize(cp, style, spanPx,
                                          provider.cellHeight(), bitmap);
            },
            out);
    }

    // Glyph-id variant used by the shaped path. The face is selected from
    // `baseCp` + `style` exactly like getGlyph(), so the id resolved during
    // shaping is rasterised from the face that produced it.
    bool getGlyphIndex(TextSize size, uint32_t baseCp, uint32_t glyph,
                       uint32_t style, int spanPx, CachedGlyph* out) {
        const uint64_t key =
            kGlyphIndexKeyFlag |
            (static_cast<uint64_t>(baseCp & 0x1FFFFFu) << 40) |
            (static_cast<uint64_t>(glyph & 0xFFFFFu) << 20) |
            (static_cast<uint64_t>(variantOf(size)) << 10) |
            (static_cast<uint64_t>(style & 3u) << 8) |
            static_cast<uint64_t>(spanPx & 0xFF);
        FontProvider& provider = fontFor(size);
        return cacheGlyph(
            key,
            [&](GlyphBitmap* bitmap) {
                return provider.rasterizeGlyphIndex(
                    baseCp, glyph, style, spanPx, provider.cellHeight(),
                    bitmap);
            },
            out);
    }

    // Emits one cached glyph with its bearing applied at (x, baseline).
    // `clipLeft` trims the quad's left edge (and the matching texture
    // coordinates), so a glyph straddling a tab-strip clip boundary shows only
    // its visible part instead of shifting right.
    void place(QuadBatch& batch, float x, float baseline,
               const CachedGlyph& glyph, const SDL_FColor& color,
               float clipLeft) {
        if (!glyph.valid) return;

        const SDL_FColor tint =
            glyph.color ? SDL_FColor{1.0f, 1.0f, 1.0f, 1.0f} : color;
        const float inv = 1.0f / rasterScale;
        const float gx = x + static_cast<float>(glyph.bx) * inv;
        const float gy = baseline - static_cast<float>(glyph.by) * inv;
        const float gw = static_cast<float>(glyph.w) * inv;
        const float gh = static_cast<float>(glyph.h) * inv;
        if (gw <= 0.0f || gh <= 0.0f) return;

        const GlyphClip clip = clipGlyphLeft(gx, gw, clipLeft);
        if (!clip.draw) return;

        const float invAtlas = 1.0f / static_cast<float>(atlasSize);
        const float v0 = static_cast<float>(glyph.rect.y) * invAtlas;
        const float u1 =
            static_cast<float>(glyph.rect.x + glyph.rect.w) * invAtlas;
        const float v1 =
            static_cast<float>(glyph.rect.y + glyph.rect.h) * invAtlas;
        float u0 = static_cast<float>(glyph.rect.x) * invAtlas;
        if (clip.cut > 0.0f) {
            u0 += (u1 - u0) * (clip.cut / gw);
        }

        // Snap the drawing origin and the visible size to the backing pixel
        // grid. Snapping the size as a length (rather than snapping both
        // corners) keeps the glyph's original raster width, so thin strokes do
        // not alternate between N and N+1 pixels from cell to cell. The UV
        // slice still describes the clipped fraction of the original bitmap.
        const PixelSnap snap{pixelScaleX, pixelScaleY};
        const float drawX = snap.x(clip.left);
        const float drawY = snap.y(gy);
        const float drawW = snap.width(gw - clip.cut);
        const float drawH = snap.height(gh);
        if (drawW <= 0.0f || drawH <= 0.0f) return;
        batch.addQuad(drawX, drawY, drawX + drawW, drawY + drawH, tint, u0,
                      v0, u1, v1);
    }

    // Shapes the cluster with HarfBuzz and resolves the glyph ids. Returns
    // false when shaping is unavailable, the face has none of the codepoints,
    // or the result is empty -- the caller then layers with FreeType.
    bool buildShapedCluster(TextSize size, std::span<const uint32_t> cps,
                            uint32_t style, int spanPx, CachedCluster* out) {
        FontProvider& provider = fontFor(size);
        if (!provider.shapeCluster(cps, style, &shapeScratch)) return false;

        const float span = static_cast<float>(spanPx);
        float pen = 0.0f;
        for (const ShapedGlyph& shaped : shapeScratch) {
            if (overflowed) return false;
            // .notdef: the shaping face has no glyph for this codepoint. Skip
            // it instead of painting a box; the base still renders.
            if (shaped.glyph == 0) {
                pen += shaped.xAdvance;
                continue;
            }
            // A mark sits on the base (zero advance, often pulled back by a
            // negative GPOS offset) and must never be dropped by the span
            // check. A spacing glyph that would start past the cell's right
            // edge is the next part of a sequence the font did not ligate, so
            // it is skipped rather than bleeding into the next cell.
            const bool mark =
                shaped.xAdvance == 0.0f && shaped.yAdvance == 0.0f;
            if (!out->pieces.empty() && !mark &&
                pen + shaped.xOffset >= span - 1.0f) {
                break;
            }

            CachedGlyph glyph;
            if (getGlyphIndex(size, cps[0], shaped.glyph, style, spanPx,
                              &glyph)) {
                out->pieces.push_back(
                    CachedCluster::Piece{glyph, pen + shaped.xOffset,
                                         shaped.yOffset});
            }
            if (overflowed) return false;
            pen += shaped.xAdvance;
        }
        return !out->pieces.empty();
    }

    // FreeType-only fallback: the base at the cell origin, every zero-width
    // mark layered on that same origin, and any spacing codepoint after the
    // base (the parts of a ZWJ sequence the font did not ligate) placed one
    // cell to the right -- but only while it still fits inside the cell.
    bool buildLayeredCluster(TextSize size, std::span<const uint32_t> cps,
                             uint32_t style, int spanPx, CachedCluster* out) {
        FontProvider& provider = fontFor(size);
        const float span = static_cast<float>(spanPx);
        const float cell = static_cast<float>(provider.cellWidth());
        float baseAdvance = 0.0f;
        for (size_t i = 0; i < cps.size(); ++i) {
            if (overflowed) return false;
            const uint32_t cp = cps[i];
            if (cp == 0 || cp == kZeroWidthJoiner) continue;

            const bool mark = codepointCellWidth(cp) == 0;
            const float x = (i > 0 && !mark) ? baseAdvance : 0.0f;
            if (i > 0 && !mark && x + cell > span) break;

            CachedGlyph glyph;
            const bool valid = getGlyph(size, cp, style, spanPx, &glyph);
            if (overflowed) return false;
            if (!valid) continue;  // a mark without a glyph: keep the base

            out->pieces.push_back(CachedCluster::Piece{glyph, x, 0.0f});
            if (i == 0) {
                baseAdvance = static_cast<float>(glyph.advance) / rasterScale;
            }
        }
        return !out->pieces.empty();
    }

    // Builds one cluster entry into the atlas. There is no mid-build re-pack:
    // an overflow aborts the frame and the caller redraws it after rebinding.
    void buildCluster(TextSize size, std::span<const uint32_t> cps,
                      uint32_t style, int spanPx, CachedCluster* out) {
        out->pieces.clear();
        bool built = false;
#if defined(POPTERM_HAVE_HARFBUZZ)
        built = buildShapedCluster(size, cps, style, spanPx, out);
        if (overflowed) return;
        if (!built) out->pieces.clear();
#endif
        if (!built) {
            built = buildLayeredCluster(size, cps, style, spanPx, out);
        }
        (void)built;
    }
};

TextPainter::TextPainter() : impl_(std::make_unique<Impl>()) {}

TextPainter::~TextPainter() = default;

Result<void> TextPainter::init(SDL_Texture* atlasTexture, int atlasSize,
                               const FontSpec& font) {
    if (!impl_) impl_ = std::make_unique<Impl>();
    Impl& d = *impl_;
    d.shutdown();

    if (!atlasTexture || atlasSize <= 0) {
        return fail("TextPainter::init: no atlas texture");
    }
    if (!d.atlas.init(atlasTexture, atlasSize)) {
        return fail("glyph atlas initialisation failed");
    }
    if (auto fontResult = d.font.init(font); !fontResult) {
        d.shutdown();
        return fail(fontResult.error().message, fontResult.error().code);
    }

    d.atlasSize = atlasSize;
    d.spec = font;
    d.rasterScale = font.rasterScale > 0.0f ? font.rasterScale : 1.0f;
    d.clearGlyphCache();
    d.clusterCache.clear();
    d.overflowed = false;
    d.insertWhiteTexel();
    ++d.atlasRevision;
    return {};
}

Result<void> TextPainter::setFont(SDL_Texture* atlasTexture, int atlasSize,
                                  const FontSpec& font) {
    if (!impl_) {
        return fail("TextPainter::setFont: painter is not initialised");
    }
    Impl& d = *impl_;

    // Renderer recreates the texture when the atlas size changes; re-attach
    // the atlas to it. An unchanged texture keeps its shelves until the reset
    // below, exactly as the monolithic renderer did.
    if (d.atlas.texture() != atlasTexture || d.atlas.size() != atlasSize) {
        d.atlas.shutdown();
        if (!d.atlas.init(atlasTexture, atlasSize)) {
            return fail("glyph atlas initialisation failed");
        }
    }
    d.atlasSize = atlasSize;

    d.smallFont.reset();
    d.smallFontTried = false;
    d.spec = FontSpec{};
    d.font.shutdown();
    d.rasterScale = font.rasterScale > 0.0f ? font.rasterScale : 1.0f;
    if (auto fontResult = d.font.init(font); !fontResult) {
        d.clearGlyphCache();
        d.clusterCache.clear();
        d.atlas.reset();
        d.overflowed = false;
        ++d.atlasRevision;
        return fail(fontResult.error().message, fontResult.error().code);
    }
    d.spec = font;

    d.clearGlyphCache();
    d.clusterCache.clear();
    d.atlas.reset();
    d.overflowed = false;
    d.insertWhiteTexel();
    ++d.atlasRevision;
    return {};
}

void TextPainter::detachAtlas() {
    if (impl_) impl_->detachAtlas();
}

void TextPainter::shutdown() {
    if (impl_) impl_->shutdown();
}

void TextPainter::beginFrame() {
    if (impl_) impl_->overflowed = false;
}

bool TextPainter::atlasOverflowed() const {
    return impl_ && impl_->overflowed;
}

Result<void> TextPainter::rebindAtlas(SDL_Texture* atlasTexture,
                                      int atlasSize) {
    if (!impl_) {
        return fail("TextPainter::rebindAtlas: painter is not initialised");
    }
    Impl& d = *impl_;
    if (!atlasTexture || atlasSize <= 0) {
        return fail("TextPainter::rebindAtlas: no atlas texture");
    }
    d.atlas.shutdown();
    if (!d.atlas.init(atlasTexture, atlasSize)) {
        return fail("glyph atlas initialisation failed");
    }
    d.atlasSize = atlasSize;
    d.clearGlyphCache();
    d.clusterCache.clear();
    d.white = AtlasRect{};
    d.overflowed = false;
    if (!d.insertWhiteTexel()) {
        return fail("glyph atlas white texel insertion failed");
    }
    ++d.atlasRevision;
    return {};
}

int TextPainter::atlasSize() const { return impl_ ? impl_->atlasSize : 0; }

std::size_t TextPainter::glyphCacheSize() const {
    return impl_ ? impl_->cache.size() : 0;
}

std::size_t TextPainter::clusterCacheSize() const {
    return impl_ ? impl_->clusterCache.size() : 0;
}

void TextPainter::releaseIdleMemory() {
    if (!impl_) return;
    Impl& d = *impl_;
    // Keep cached glyphs/clusters (visible text would otherwise re-rasterise
    // on show); only drop bucket slack and idle scratch capacity.
    d.cache.rehash(d.cache.size());
    d.clusterCache.rehash(d.clusterCache.size());
    if (d.shapeScratch.empty()) {
        releaseCapacity(d.shapeScratch);
    } else {
        shrinkCapacity(d.shapeScratch);
    }
}

int TextPainter::cellWidth(TextSize size) const {
    return impl_ ? impl_->fontFor(size).cellWidth() : 0;
}

int TextPainter::cellHeight(TextSize size) const {
    return impl_ ? impl_->fontFor(size).cellHeight() : 0;
}

float TextPainter::ascent(TextSize size) const {
    return impl_ ? impl_->fontFor(size).ascent() : 0.0f;
}

void TextPainter::setPixelScale(float scaleX, float scaleY) {
    if (!impl_) return;
    impl_->pixelScaleX = scaleX;
    impl_->pixelScaleY = scaleY;
}

const AtlasRect& TextPainter::white() const {
    static const AtlasRect kEmpty{};
    return impl_ ? impl_->white : kEmpty;
}

uint64_t TextPainter::atlasGeneration() const {
    return impl_ ? impl_->atlasRevision : 0;
}

void TextPainter::addGlyph(QuadBatch& batch, float left, float baseline,
                           uint32_t cp, uint32_t style, int spanPx,
                           const SDL_FColor& color, TextSize size,
                           float clipLeft) {
    if (!impl_) return;
    Impl& d = *impl_;
    if (d.overflowed) return;

    Impl::CachedGlyph glyph;
    if (!d.getGlyph(size, cp, style, spanPx, &glyph)) return;
    d.place(batch, left, baseline, glyph, color, clipLeft);
}

void TextPainter::addCluster(QuadBatch& batch, float left, float baseline,
                             std::span<const uint32_t> cps, uint32_t style,
                             int spanPx, const SDL_FColor& color, TextSize size,
                             float clipLeft) {
    if (!impl_ || cps.empty()) return;
    if (cps.size() == 1) {
        addGlyph(batch, left, baseline, cps[0], style, spanPx, color, size,
                 clipLeft);
        return;
    }
    Impl& d = *impl_;
    if (d.overflowed) return;

    const uint64_t key =
        clusterKey(cps, style, spanPx, Impl::variantOf(size));
    auto it = d.clusterCache.find(key);
    if (it == d.clusterCache.end()) {
        Impl::CachedCluster entry;
        d.buildCluster(size, cps, style, spanPx, &entry);
        if (d.overflowed) return;  // frame will be redrawn against new atlas
        if (d.clusterCache.size() >= kMaxClusterCacheEntries) {
            d.clusterCache.clear();
        }
        it = d.clusterCache.emplace(key, std::move(entry)).first;
    }
    for (const Impl::CachedCluster::Piece& piece : it->second.pieces) {
        d.place(batch, left + piece.dx, baseline - piece.dy, piece.glyph,
                color, clipLeft);
    }
}

void TextPainter::drawText(QuadBatch& batch, const std::string& utf8,
                           float left, float baseline, float rightLimit,
                           const SDL_FColor& color, TextSize size,
                           float clipLeft) {
    if (!impl_ || impl_->overflowed) return;
    const int cellW = impl_->fontFor(size).cellWidth();
    const int maxW = static_cast<int>(rightLimit - left);
    const LabelFit fit = fitLabel(utf8, cellW, maxW);
    if (!fit.draw) return;

    const char* p = utf8.data();
    size_t remaining = fit.bytes;
    float px = left;
    // A base codepoint plus the zero-width codepoints after it form one
    // grapheme cluster. fitLabel() guaranteed the prefix never splits one, so
    // grouping here keeps the marks on their base instead of dropping them
    // (they take no cell, so a per-codepoint loop used to skip them).
    std::array<uint32_t, 6> cluster{};
    while (remaining > 0) {
        if (impl_->overflowed) return;
        const Uint32 first = SDL_StepUTF8(&p, &remaining);
        if (first == 0) break;

        size_t count = 1;
        cluster[0] = first;
        while (remaining > 0 && count < cluster.size()) {
            const char* look = p;
            size_t lookRemaining = remaining;
            const Uint32 next = SDL_StepUTF8(&look, &lookRemaining);
            if (next == 0 || codepointCellWidth(next) > 0) break;
            cluster[count++] = next;
            p = look;
            remaining = lookRemaining;
        }

        const int w = codepointCellWidth(first);
        if (w <= 0) continue;  // a mark with no base to anchor it to
        const float advance = static_cast<float>(w * cellW);
        // Cells fully left of the clip are hidden; a cell that straddles it
        // is still emitted and addCluster trims each glyph at the boundary.
        if (px + advance > clipLeft) {
            addCluster(batch, px, baseline,
                       std::span<const uint32_t>(cluster.data(), count), 0,
                       w * cellW, color, size, clipLeft);
        }
        px += advance;
    }
    if (impl_->overflowed) return;
    if (fit.truncated && px + static_cast<float>(cellW) <= rightLimit &&
        px + static_cast<float>(cellW) > clipLeft) {
        addGlyph(batch, px, baseline, 0x2026u, 0, cellW, color, size,
                 clipLeft);
    }
}

}  // namespace pt
