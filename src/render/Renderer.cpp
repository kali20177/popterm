// Terminal renderer: background runs, FreeType glyph atlas quads, decorations
// and the block cursor all batched into SDL_RenderGeometry calls.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/Types.h"
#include "render/GlyphAtlas.h"
#include "render/FontProvider.h"
#include "render/Renderer.h"
#include "term/ScreenView.h"

namespace pt {

namespace {

constexpr int kMaxQuads = 8192;

uint32_t resolveRgb(const Color& c, const Theme& theme, int depth = 0) {
    switch (c.kind()) {
        case Color::kRgb:
            return c.rgbValue();
        case Color::kPalette:
            if (depth >= 4) return 0xFFFFFFu;
            return resolveRgb(theme.palette[c.index()], theme, depth + 1);
        case Color::kDefaultFg:
            if (depth >= 4) return 0xFFFFFFu;
            return resolveRgb(theme.defaultFg, theme, depth + 1);
        case Color::kDefaultBg:
            if (depth >= 4) return 0x000000u;
            return resolveRgb(theme.defaultBg, theme, depth + 1);
        default:
            return 0xFFFFFFu;
    }
}

SDL_FColor toFColor(uint32_t rgb) {
    return SDL_FColor{static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f,
                      static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f,
                      static_cast<float>(rgb & 0xFFu) / 255.0f, 1.0f};
}

SDL_FColor halfBlend(const SDL_FColor& fg, const SDL_FColor& bg) {
    return SDL_FColor{(fg.r + bg.r) * 0.5f, (fg.g + bg.g) * 0.5f,
                      (fg.b + bg.b) * 0.5f, fg.a};
}

// HiDPI bakes scale^2 more texels per glyph, so a shelf-packed 1024 atlas
// fills much sooner; give the extra density room before re-packing kicks in.
int effectiveAtlasSize(const FontSpec& font) {
    int size = font.atlasSize;
    if (size < 2) size = 1024;
    if (font.rasterScale > 1.5f && size < 2048) size = 2048;
    return size;
}

}  // namespace

struct Renderer::Impl {
    struct CachedGlyph {
        AtlasRect rect;
        int w = 0;
        int h = 0;
        int bx = 0;
        int by = 0;
        bool valid = false;
        bool color = false;
    };

    SDL_Renderer* renderer = nullptr;
    SDL_Texture* atlasTexture = nullptr;
    int atlasSize = 0;
    float rasterScale = 1.0f;
    FontProvider font;
    GlyphAtlas atlas;
    Theme theme{};
    FontSpec spec{};
    AtlasRect white;
    std::unordered_map<uint64_t, CachedGlyph> cache;
    std::vector<SDL_Vertex> vertices;
    std::vector<int> indices;

    ~Impl() { shutdown(); }

    void shutdown() {
        atlas.shutdown();
        font.shutdown();
        if (atlasTexture) {
            SDL_DestroyTexture(atlasTexture);
            atlasTexture = nullptr;
        }
        atlasSize = 0;
        cache.clear();
        vertices.clear();
        indices.clear();
        white = AtlasRect{};
        renderer = nullptr;
    }

    bool createAtlasTexture(int size, std::string* err) {
        // RGBA32 == R,G,B,A byte order on disk; the atlas stores white +
        // alpha for coverage glyphs and real RGBA for colour emoji.
        atlasTexture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                         SDL_TEXTUREACCESS_STATIC, size, size);
        if (!atlasTexture) {
            if (err) *err = std::string("SDL_CreateTexture failed: ") +
                            SDL_GetError();
            return false;
        }
        if (!SDL_SetTextureBlendMode(atlasTexture, SDL_BLENDMODE_BLEND) ||
            !SDL_SetTextureScaleMode(atlasTexture, SDL_SCALEMODE_NEAREST)) {
            if (err) *err = std::string("SDL texture setup failed: ") +
                            SDL_GetError();
            SDL_DestroyTexture(atlasTexture);
            atlasTexture = nullptr;
            return false;
        }
        atlasSize = size;
        if (!atlas.init(atlasTexture, size)) {
            if (err) *err = "glyph atlas initialisation failed";
            SDL_DestroyTexture(atlasTexture);
            atlasTexture = nullptr;
            atlasSize = 0;
            return false;
        }
        return true;
    }

    bool insertWhiteTexel() {
        uint8_t alpha = 255;
        white = AtlasRect{};
        return atlas.insert(1, 1, &alpha, 1, &white);
    }

    void flush() {
        if (vertices.empty()) return;
        SDL_RenderGeometry(renderer, atlasTexture, vertices.data(),
                           static_cast<int>(vertices.size()), indices.data(),
                           static_cast<int>(indices.size()));
        vertices.clear();
        indices.clear();
    }

    void addQuad(float x0, float y0, float x1, float y1,
                 const SDL_FColor& color, float u0, float v0, float u1,
                 float v1) {
        const int base = static_cast<int>(vertices.size());
        vertices.push_back(SDL_Vertex{{x0, y0}, color, {u0, v0}});
        vertices.push_back(SDL_Vertex{{x1, y0}, color, {u1, v0}});
        vertices.push_back(SDL_Vertex{{x1, y1}, color, {u1, v1}});
        vertices.push_back(SDL_Vertex{{x0, y1}, color, {u0, v1}});
        indices.push_back(base);
        indices.push_back(base + 1);
        indices.push_back(base + 2);
        indices.push_back(base);
        indices.push_back(base + 2);
        indices.push_back(base + 3);
        if (static_cast<int>(vertices.size()) >= kMaxQuads * 4) flush();
    }

    void addSolidQuad(float x0, float y0, float x1, float y1,
                      const SDL_FColor& color) {
        const float u = (static_cast<float>(white.x) + 0.5f) /
                        static_cast<float>(atlasSize);
        const float v = (static_cast<float>(white.y) + 0.5f) /
                        static_cast<float>(atlasSize);
        addQuad(x0, y0, x1, y1, color, u, v, u, v);
    }

    // Arbitrary convex quad (used for rotated gear teeth). All corners sample
    // the single white texel.
    void addPoly4(const float xs[4], const float ys[4], const SDL_FColor& c) {
        const float u = (static_cast<float>(white.x) + 0.5f) /
                        static_cast<float>(atlasSize);
        const float v = (static_cast<float>(white.y) + 0.5f) /
                        static_cast<float>(atlasSize);
        const int base = static_cast<int>(vertices.size());
        for (int i = 0; i < 4; ++i) {
            vertices.push_back(SDL_Vertex{{xs[i], ys[i]}, c, {u, v}});
        }
        indices.push_back(base);
        indices.push_back(base + 1);
        indices.push_back(base + 2);
        indices.push_back(base);
        indices.push_back(base + 2);
        indices.push_back(base + 3);
        if (static_cast<int>(vertices.size()) >= kMaxQuads * 4) flush();
    }

    void addDisc(float cx, float cy, float radius, int segments,
                 const SDL_FColor& color) {
        if (radius <= 0.0f || segments < 3) return;
        const float u = (static_cast<float>(white.x) + 0.5f) /
                        static_cast<float>(atlasSize);
        const float v = (static_cast<float>(white.y) + 0.5f) /
                        static_cast<float>(atlasSize);
        const int base = static_cast<int>(vertices.size());
        vertices.push_back(SDL_Vertex{{cx, cy}, color, {u, v}});
        for (int i = 0; i <= segments; ++i) {
            const float a = 6.2831853f * static_cast<float>(i) /
                            static_cast<float>(segments);
            vertices.push_back(SDL_Vertex{
                {cx + std::cos(a) * radius, cy + std::sin(a) * radius},
                color,
                {u, v}});
        }
        for (int i = 0; i < segments; ++i) {
            indices.push_back(base);
            indices.push_back(base + 1 + i);
            indices.push_back(base + 2 + i);
        }
        if (static_cast<int>(vertices.size()) >= kMaxQuads * 4) flush();
    }

    void drawGear(const Rect& r, const SDL_FColor& color,
                  const SDL_FColor& holeColor) {
        const float cx = static_cast<float>(r.x) + static_cast<float>(r.w) * 0.5f;
        const float cy = static_cast<float>(r.y) + static_cast<float>(r.h) * 0.5f;
        const float outer = static_cast<float>(std::min(r.w, r.h)) * 0.5f - 1.0f;
        const float root = outer * 0.62f;
        const float hole = outer * 0.32f;
        // Below ~8px radius eight teeth merge into a blob; six read better.
        const int kTeeth = outer < 8.0f ? 6 : 8;

        addDisc(cx, cy, root, 24, color);
        for (int i = 0; i < kTeeth; ++i) {
            const float a = 6.2831853f * static_cast<float>(i) /
                            static_cast<float>(kTeeth);
            const float halfRoot = 0.30f;
            const float halfTip = 0.17f;
            const float xs[4] = {
                cx + std::cos(a - halfRoot) * root,
                cx + std::cos(a - halfTip) * outer,
                cx + std::cos(a + halfTip) * outer,
                cx + std::cos(a + halfRoot) * root};
            const float ys[4] = {
                cy + std::sin(a - halfRoot) * root,
                cy + std::sin(a - halfTip) * outer,
                cy + std::sin(a + halfTip) * outer,
                cy + std::sin(a + halfRoot) * root};
            addPoly4(xs, ys, color);
        }
        addDisc(cx, cy, hole, 20, holeColor);
    }

    bool getGlyph(uint32_t cp, uint32_t style, int spanPx, CachedGlyph* out) {
        // The sprite depends on the cell span: a fallback glyph that is too
        // wide for its cell is scaled to fit, so width-1 and width-2 uses of
        // the same codepoint need separate entries.
        const uint64_t key = (static_cast<uint64_t>(cp) << 10) |
                             (static_cast<uint64_t>(style & 3u) << 8) |
                             static_cast<uint64_t>(spanPx & 0xFF);
        auto it = cache.find(key);
        if (it != cache.end()) {
            *out = it->second;
            return it->second.valid;
        }

        CachedGlyph glyph;
        GlyphBitmap bitmap;
        if (font.rasterize(cp, style, spanPx, font.cellHeight(), &bitmap)) {
            glyph.w = bitmap.w;
            glyph.h = bitmap.h;
            glyph.bx = bitmap.bearingX;
            glyph.by = bitmap.bearingY;
            glyph.color = bitmap.color;
            if (bitmap.w > 0 && bitmap.h > 0) {
                auto pack = [&]() -> bool {
                    if (bitmap.color) {
                        return atlas.insertRGBA(bitmap.w, bitmap.h,
                                                bitmap.rgba.data(),
                                                bitmap.w * 4, &glyph.rect);
                    }
                    return atlas.insert(bitmap.w, bitmap.h,
                                        bitmap.pixels.data(), bitmap.w,
                                        &glyph.rect);
                };
                bool inserted = pack();
                if (!inserted) {
                    // Atlas full: drop everything and re-pack this frame.
                    atlas.reset();
                    cache.clear();
                    white = AtlasRect{};
                    insertWhiteTexel();
                    inserted = pack();
                }
                if (!inserted) {
                    glyph.rect = AtlasRect{};
                    glyph.w = 0;
                    glyph.h = 0;
                    glyph.color = false;
                }
            }
            glyph.valid = glyph.rect.valid();
        }

        cache.emplace(key, glyph);
        *out = glyph;
        return glyph.valid;
    }

    // Places a rasterised glyph so its baseline sits at `baseline` (logical
    // pixels). Bitmap metrics are device pixels, so they are divided by the
    // raster scale: on a 2x output the quad covers exactly the glyph's texels.
    void addGlyph(float left, float baseline, uint32_t cp, uint32_t style,
                  int spanPx, const SDL_FColor& color) {
        CachedGlyph glyph;
        if (!getGlyph(cp, style, spanPx, &glyph)) return;

        const SDL_FColor tint =
            glyph.color ? SDL_FColor{1.0f, 1.0f, 1.0f, 1.0f} : color;
        const float inv = 1.0f / rasterScale;
        const float gx = left + static_cast<float>(glyph.bx) * inv;
        const float gy = baseline - static_cast<float>(glyph.by) * inv;
        const float gw = static_cast<float>(glyph.w) * inv;
        const float gh = static_cast<float>(glyph.h) * inv;
        const float invAtlas = 1.0f / static_cast<float>(atlasSize);
        const float u0 = static_cast<float>(glyph.rect.x) * invAtlas;
        const float v0 = static_cast<float>(glyph.rect.y) * invAtlas;
        const float u1 =
            static_cast<float>(glyph.rect.x + glyph.rect.w) * invAtlas;
        const float v1 =
            static_cast<float>(glyph.rect.y + glyph.rect.h) * invAtlas;
        addQuad(gx, gy, gx + gw, gy + gh, tint, u0, v0, u1, v1);
    }

    // The thin strip above the grid: tab backgrounds, labels, close crosses,
    // "+" and the settings gear. Rects come from ui/TabBar layout, so drawing
    // and hit-testing can never disagree.
    void drawTabBar(const TabBarOverlay& bar, int windowW, int cellW, int cellH,
                    float ascent) {
        const SDL_FColor bg = toFColor(resolveRgb(theme.defaultBg, theme));
        const SDL_FColor fg = toFColor(resolveRgb(theme.defaultFg, theme));
        auto mix = [](const SDL_FColor& a, const SDL_FColor& b, float t) {
            return SDL_FColor{a.r + (b.r - a.r) * t,
                              a.g + (b.g - a.g) * t,
                              a.b + (b.b - a.b) * t, 1.0f};
        };
        const SDL_FColor barBg = mix(bg, fg, 0.07f);
        const SDL_FColor border = mix(bg, fg, 0.20f);
        const SDL_FColor hoverBg = mix(bg, fg, 0.13f);
        const SDL_FColor dimText = mix(bg, fg, 0.42f);
        const SDL_FColor iconColor = mix(bg, fg, 0.72f);
        SDL_FColor accent = toFColor(resolveRgb(theme.cursor, theme));
        accent = mix(accent, fg, 0.20f);

        const float fullW = static_cast<float>(windowW);
        const float barH = static_cast<float>(bar.height);
        addSolidQuad(0.0f, 0.0f, fullW, barH, barBg);
        addSolidQuad(0.0f, barH - 1.0f, fullW, barH, border);

        auto drawLabel = [&](const std::string& text, float left,
                             float rightLimit, float baseline,
                             const SDL_FColor& color) {
            const int maxW = static_cast<int>(rightLimit - left);
            // One cell is the smallest useful label: without room for it a
            // truncated label could only be an ellipsis spilling over the
            // close reserve, so draw nothing.
            if (maxW < cellW || text.empty()) return;
            const size_t fit = tabTextFit(text, cellW, maxW);
            const bool cut = fit < text.size();
            const size_t shown =
                cut ? tabTextFit(text, cellW, maxW - cellW) : fit;
            const std::string prefix = text.substr(0, shown);
            const char* p = prefix.data();
            size_t remaining = prefix.size();
            float px = left;
            while (remaining > 0) {
                const Uint32 cp = SDL_StepUTF8(&p, &remaining);
                if (cp == 0) break;
                const int w = codepointCellWidth(cp);
                if (w <= 0) continue;
                addGlyph(px, baseline, cp, 0, w * cellW, color);
                px += static_cast<float>(w * cellW);
            }
            if (cut && px + static_cast<float>(cellW) <= rightLimit) {
                addGlyph(px, baseline, 0x2026u, 0, cellW, color);
            }
        };

        for (const TabBarItem& item : bar.items) {
            if (item.rect.w <= 0 || item.rect.h <= 0) continue;
            const float x0 = static_cast<float>(item.rect.x);
            const float y0 = static_cast<float>(item.rect.y);
            const float x1 = static_cast<float>(item.rect.x + item.rect.w);
            const float y1 = static_cast<float>(item.rect.y + item.rect.h);

            if (item.active) {
                addSolidQuad(x0, y0, x1, y1, bg);
                addSolidQuad(x0, y1 - 2.0f, x1, y1, accent);
            } else if (item.hovered) {
                addSolidQuad(x0, y0, x1, y1, hoverBg);
            }

            const float baseline =
                y0 + (static_cast<float>(item.rect.h) -
                      static_cast<float>(cellH)) *
                         0.5f +
                ascent;
            const SDL_FColor textColor =
                item.active ? fg
                            : (item.hovered ? mix(bg, fg, 0.88f) : dimText);

            // The layout owns the close reserve: the label area ends before
            // the cross, so an ellipsis can never paint over it.
            const float textX0 = static_cast<float>(item.textRect.x);
            const float textX1 =
                textX0 + static_cast<float>(item.textRect.w);
            drawLabel(item.title, textX0, textX1, baseline, textColor);

            if (item.showClose) {
                const float cx0 = static_cast<float>(item.closeRect.x);
                const float cy0 = static_cast<float>(item.closeRect.y);
                const float cx1 = cx0 + static_cast<float>(item.closeRect.w);
                const float cy1 = cy0 + static_cast<float>(item.closeRect.h);
                if (item.closeHovered) {
                    addSolidQuad(cx0, cy0, cx1, cy1, mix(bg, fg, 0.24f));
                }
                const SDL_FColor cross =
                    item.closeHovered ? fg : mix(bg, fg, 0.60f);
                const float ccx = (cx0 + cx1) * 0.5f;
                const float left = ccx - static_cast<float>(cellW) * 0.5f;
                drawLabel("\xC3\x97", left,
                          left + static_cast<float>(cellW) * 2.0f, baseline,
                          cross);
            }
        }

        if (bar.plusRect.w > 0 && bar.plusRect.h > 0) {
            const float x0 = static_cast<float>(bar.plusRect.x);
            const float y0 = static_cast<float>(bar.plusRect.y);
            const float x1 = x0 + static_cast<float>(bar.plusRect.w);
            const float y1 = y0 + static_cast<float>(bar.plusRect.h);
            if (bar.plusHovered) addSolidQuad(x0, y0, x1, y1, hoverBg);
            const float cx = (x0 + x1) * 0.5f;
            const float cy = (y0 + y1) * 0.5f;
            const float arm = static_cast<float>(bar.plusRect.w) * 0.26f;
            const SDL_FColor c = bar.plusHovered ? fg : iconColor;
            addSolidQuad(cx - arm, cy - 1.0f, cx + arm, cy + 1.0f, c);
            addSolidQuad(cx - 1.0f, cy - arm, cx + 1.0f, cy + arm, c);
        }

        if (bar.gearRect.w > 0 && bar.gearRect.h > 0) {
            const float x0 = static_cast<float>(bar.gearRect.x);
            const float y0 = static_cast<float>(bar.gearRect.y);
            const float x1 = x0 + static_cast<float>(bar.gearRect.w);
            const float y1 = y0 + static_cast<float>(bar.gearRect.h);
            if (bar.gearHovered) addSolidQuad(x0, y0, x1, y1, hoverBg);
            drawGear(bar.gearRect, bar.gearHovered ? fg : iconColor,
                     bar.gearHovered ? hoverBg : barBg);
        }
    }
};

Renderer::Renderer() : impl_(std::make_unique<Impl>()) {}

Renderer::~Renderer() = default;

bool Renderer::init(SDL_Renderer* renderer, const FontSpec& font,
                    const Theme& theme, std::string* err) {
    if (!impl_) impl_ = std::make_unique<Impl>();
    impl_->shutdown();

    if (!renderer) {
        if (err) *err = "Renderer::init: null SDL_Renderer";
        return false;
    }

    impl_->renderer = renderer;
    impl_->theme = theme;
    impl_->rasterScale = font.rasterScale > 0.0f ? font.rasterScale : 1.0f;

    const int size = effectiveAtlasSize(font);

    if (!impl_->createAtlasTexture(size, err)) {
        impl_->shutdown();
        return false;
    }
    if (!impl_->font.init(font, err)) {
        impl_->shutdown();
        return false;
    }

    impl_->spec = font;
    impl_->vertices.reserve(static_cast<size_t>(kMaxQuads) * 4);
    impl_->indices.reserve(static_cast<size_t>(kMaxQuads) * 6);
    impl_->cache.clear();
    impl_->insertWhiteTexel();

    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    return true;
}

void Renderer::shutdown() {
    if (impl_) impl_->shutdown();
}

bool Renderer::setFont(const FontSpec& font, std::string* err) {
    if (!impl_ || !impl_->renderer) {
        if (err) *err = "Renderer::setFont: renderer is not initialised";
        return false;
    }

    Impl& d = *impl_;
    const int size = effectiveAtlasSize(font);

    if (!d.atlasTexture || size != d.atlasSize) {
        d.atlas.shutdown();
        if (d.atlasTexture) {
            SDL_DestroyTexture(d.atlasTexture);
            d.atlasTexture = nullptr;
        }
        d.atlasSize = 0;
        if (!d.createAtlasTexture(size, err)) return false;
    }

    d.font.shutdown();
    d.rasterScale = font.rasterScale > 0.0f ? font.rasterScale : 1.0f;
    if (!d.font.init(font, err)) {
        d.cache.clear();
        d.atlas.reset();
        return false;
    }

    d.spec = font;
    d.cache.clear();
    d.atlas.reset();
    d.insertWhiteTexel();
    return true;
}

void Renderer::setTheme(const Theme& theme) {
    if (impl_) impl_->theme = theme;
}

int Renderer::cellWidth() const { return impl_ ? impl_->font.cellWidth() : 0; }

int Renderer::cellHeight() const {
    return impl_ ? impl_->font.cellHeight() : 0;
}


int Renderer::widthForCols(int cols) const {
    const int cw = cellWidth();
    if (cols <= 0 || cw <= 0) return 0;
    return cols * cw;
}

int Renderer::heightForRows(int rows) const {
    const int ch = cellHeight();
    if (rows <= 0 || ch <= 0) return 0;
    return rows * ch;
}

int Renderer::colsForWidth(int px) const {
    const int cw = cellWidth();
    if (cw <= 0) return 1;
    const int cols = px / cw;
    return cols < 1 ? 1 : cols;
}

int Renderer::rowsForHeight(int px) const {
    const int ch = cellHeight();
    if (ch <= 0) return 1;
    const int rows = px / ch;
    return rows < 1 ? 1 : rows;
}

void Renderer::draw(const ScreenView& screen, int windowW, int windowH,
                    int padding, bool focused, const SelRange* selection,
                    bool cursorVisible, const PreeditOverlay* preedit,
                    const MenuOverlay* menu, const TabBarOverlay* tabBar) {
    if (!impl_) return;
    Impl& d = *impl_;
    if (!d.renderer || !d.atlasTexture) return;

    const int cw = d.font.cellWidth();
    const int ch = d.font.cellHeight();
    const float ascent = d.font.ascent();
    if (cw <= 0 || ch <= 0) return;

    const int cols = screen.cols();
    const int rows = screen.rows();
    if (cols <= 0 || rows <= 0) return;

    d.vertices.clear();
    d.indices.clear();

    // Opaque base layer so areas outside the grid never keep stale pixels.
    const SDL_FColor base = toFColor(resolveRgb(d.theme.defaultBg, d.theme));
    SDL_SetRenderDrawColorFloat(d.renderer, base.r, base.g, base.b, base.a);
    const SDL_FRect full{0.0f, 0.0f, static_cast<float>(windowW),
                         static_cast<float>(windowH)};
    SDL_RenderFillRect(d.renderer, &full);

    const int barHeight =
        tabBar ? std::clamp(tabBar->height, 0, windowH) : 0;
    const int gridTop = padding + barHeight;
    if (barHeight > 0) d.drawTabBar(*tabBar, windowW, cw, ch, ascent);

    for (int y = 0; y < rows; ++y) {
        const float rowTop = static_cast<float>(gridTop + y * ch);

        // Background runs: one quad per run of equal, non-default bg.
        int runStart = -1;
        uint32_t runRgb = 0;
        for (int x = 0; x < cols; ++x) {
            const Cell cell = screen.cell(x, y);
            const Color bg =
                (cell.flags & kCellReverse) ? cell.fg : cell.bg;
            const uint32_t rgb = resolveRgb(bg, d.theme);
            const bool visible = !bg.isDefaultBg();

            if (visible && runStart >= 0 && rgb == runRgb) continue;
            if (runStart >= 0) {
                d.addSolidQuad(static_cast<float>(padding + runStart * cw),
                               rowTop,
                               static_cast<float>(padding + x * cw),
                               rowTop + static_cast<float>(ch),
                               toFColor(runRgb));
                runStart = -1;
            }
            if (visible) {
                runStart = x;
                runRgb = rgb;
            }
        }
        if (runStart >= 0) {
            d.addSolidQuad(static_cast<float>(padding + runStart * cw), rowTop,
                           static_cast<float>(padding + cols * cw),
                           rowTop + static_cast<float>(ch),
                           toFColor(runRgb));
        }

        // Selection highlight sits between the background and the glyphs, so
        // text stays legible while the row is highlighted.
        if (selection && !selection->empty() && y >= selection->startY &&
            y <= selection->endY) {
            const int x0 =
                std::max(0, y == selection->startY ? selection->startX : 0);
            const int x1 = std::min(
                cols - 1, y == selection->endY ? selection->endX : cols - 1);
            if (x0 <= x1) {
                SDL_FColor sel = toFColor(resolveRgb(d.theme.selection, d.theme));
                sel.a = 0.45f;
                d.addSolidQuad(static_cast<float>(padding + x0 * cw), rowTop,
                               static_cast<float>(padding + (x1 + 1) * cw),
                               rowTop + static_cast<float>(ch), sel);
            }
        }

        for (int x = 0; x < cols; ++x) {
            const Cell cell = screen.cell(x, y);
            if (cell.width() == 0 || cell.isWideRight()) continue;

            const bool reverse = (cell.flags & kCellReverse) != 0;
            const Color fgColor = reverse ? cell.bg : cell.fg;
            const Color bgColor = reverse ? cell.fg : cell.bg;
            SDL_FColor fg = toFColor(resolveRgb(fgColor, d.theme));
            const SDL_FColor bg = toFColor(resolveRgb(bgColor, d.theme));
            if (cell.flags & kCellDim) fg = halfBlend(fg, bg);

            const uint32_t style = ((cell.flags & kCellBold) ? 1u : 0u) |
                                   ((cell.flags & kCellItalic) ? 2u : 0u);
            const float cellLeft = static_cast<float>(padding + x * cw);
            const int spanPx = (cell.width() >= 2 ? 2 : 1) * cw;
            const float span = static_cast<float>(spanPx);

            if (cell.cp > 0x20) {
                d.addGlyph(cellLeft, rowTop + ascent, cell.cp, style, spanPx,
                           fg);
            }

            if (cell.flags & kCellUnderline) {
                const int thickness = ch >= 20 ? 2 : 1;
                const float uy = rowTop + ascent + 2.0f;
                d.addSolidQuad(cellLeft, uy, cellLeft + span, uy + thickness,
                               fg);
            }
            if (cell.flags & kCellStrike) {
                const float sy = rowTop + static_cast<float>(ch / 2);
                d.addSolidQuad(cellLeft, sy, cellLeft + span, sy + 1.0f, fg);
            }
        }
    }

    // IME preedit: drawn at the cursor, underlined, and never sent to the PTY
    // until SDL reports the committed text.
    if (preedit && !preedit->text.empty()) {
        const int startX = std::clamp(preedit->x, 0, cols - 1);
        const int startY = std::clamp(preedit->y, 0, rows - 1);
        const float rowTop = static_cast<float>(gridTop + startY * ch);
        const float underlineY =
            rowTop + std::min(static_cast<float>(ch - 1), ascent + 2.0f);
        const SDL_FColor preeditColor =
            toFColor(resolveRgb(d.theme.defaultFg, d.theme));

        int cellX = startX;
        float px = static_cast<float>(padding + startX * cw);
        const char* p = preedit->text.data();
        size_t remaining = preedit->text.size();
        while (remaining > 0) {
            const Uint32 cp = SDL_StepUTF8(&p, &remaining);
            if (cp == 0) break;
            const int width = codepointCellWidth(cp);
            if (width <= 0) continue;
            if (cellX + width > cols) break;

            const int span = width * cw;
            if (cp > 0x20) {
                d.addGlyph(px, rowTop + ascent, cp, 0, span, preeditColor);
            }
            d.addSolidQuad(px, underlineY, px + static_cast<float>(span),
                           underlineY + 1.0f, preeditColor);
            px += static_cast<float>(span);
            cellX += width;
        }
    }

    // Cursor. A block cursor fills the cell and repaints the glyph in the
    // background colour; bar/underline cursors leave the glyph untouched.
    const CursorState cur = screen.cursor();
    const bool composing = preedit && !preedit->text.empty();
    if (!composing && focused && cursorVisible && cur.visible && cur.x >= 0 &&
        cur.x < cols && cur.y >= 0 && cur.y < rows) {
        const Cell cell = screen.cell(cur.x, cur.y);
        const int wide = (cell.width() >= 2 && cur.x + 1 < cols) ? 2 : 1;
        const float x0 = static_cast<float>(padding + cur.x * cw);
        const float y0 = static_cast<float>(gridTop + cur.y * ch);
        const float cursorRight =
            x0 + static_cast<float>(wide * cw);
        const float cursorBottom = y0 + static_cast<float>(ch);
        const SDL_FColor cursorColor =
            toFColor(resolveRgb(d.theme.cursor, d.theme));

        const int shape = cur.shape;
        if (shape == 3) {  // bar
            d.addSolidQuad(x0, y0, x0 + 2.0f, cursorBottom, cursorColor);
        } else if (shape == 2) {  // underline
            d.addSolidQuad(x0, cursorBottom - 2.0f, cursorRight, cursorBottom,
                           cursorColor);
        } else {
            d.addSolidQuad(x0, y0, cursorRight, cursorBottom, cursorColor);

            if (cell.cp > 0x20 && !cell.isWideRight()) {
                const uint32_t style = ((cell.flags & kCellBold) ? 1u : 0u) |
                                       ((cell.flags & kCellItalic) ? 2u : 0u);
                d.addGlyph(x0, y0 + ascent, cell.cp, style, wide * cw,
                           toFColor(resolveRgb(d.theme.defaultBg, d.theme)));
            }
        }
    }

    // Inline context menu, drawn above everything else.
    if (menu && menu->w > 0 && menu->h > 0 && menu->itemHeight > 0) {
        const SDL_FColor bg = toFColor(resolveRgb(d.theme.defaultBg, d.theme));
        const SDL_FColor fg = toFColor(resolveRgb(d.theme.defaultFg, d.theme));
        auto mix = [](const SDL_FColor& a, const SDL_FColor& b, float t) {
            return SDL_FColor{a.r + (b.r - a.r) * t,
                              a.g + (b.g - a.g) * t,
                              a.b + (b.b - a.b) * t, 1.0f};
        };
        const SDL_FColor panel = mix(bg, fg, 0.08f);
        const SDL_FColor border = mix(bg, fg, 0.30f);
        const SDL_FColor disabled = mix(fg, bg, 0.55f);

        const float x0 = static_cast<float>(menu->x);
        const float y0 = static_cast<float>(menu->y);
        const float x1 = x0 + static_cast<float>(menu->w);
        const float y1 = y0 + static_cast<float>(menu->h);

        d.addSolidQuad(x0 + 3.0f, y0 + 3.0f, x1 + 3.0f, y1 + 3.0f,
                       SDL_FColor{0.0f, 0.0f, 0.0f, 0.35f});
        d.addSolidQuad(x0, y0, x1, y1, panel);
        d.addSolidQuad(x0, y0, x1, y0 + 1.0f, border);
        d.addSolidQuad(x0, y1 - 1.0f, x1, y1, border);
        d.addSolidQuad(x0, y0, x0 + 1.0f, y1, border);
        d.addSolidQuad(x1 - 1.0f, y0, x1, y1, border);

        auto drawLabel = [&](const std::string& label, float left,
                             float rightLimit, float top,
                             const SDL_FColor& color) {
            const int maxW = static_cast<int>(rightLimit - left);
            if (maxW < cw || label.empty()) return;
            const size_t fit = tabTextFit(label, cw, maxW);
            const bool cut = fit < label.size();
            const size_t shown =
                cut ? tabTextFit(label, cw, maxW - cw) : fit;
            const std::string prefix = label.substr(0, shown);
            const char* p = prefix.data();
            size_t remaining = prefix.size();
            float px = left;
            while (remaining > 0) {
                const Uint32 cp = SDL_StepUTF8(&p, &remaining);
                if (cp == 0) break;
                const int w = codepointCellWidth(cp);
                if (w <= 0) continue;
                d.addGlyph(px, top + ascent, cp, 0, w * cw, color);
                px += static_cast<float>(w * cw);
            }
            if (cut && px + static_cast<float>(cw) <= rightLimit) {
                d.addGlyph(px, top + ascent, 0x2026u, 0, cw, color);
            }
        };

        const float itemLeft = x0 + 12.0f;
        const float itemRight = x1 - 12.0f;
        const std::string labels[] = {menu->copyLabel, menu->pasteLabel,
                                      menu->settingsLabel};
        const int itemCount =
            static_cast<int>(sizeof(labels) / sizeof(labels[0]));
        for (int i = 0; i < itemCount; ++i) {
            const bool enabled = i == 0 ? menu->copyEnabled : true;
            const float iy = y0 + static_cast<float>(kMenuPadding) +
                             static_cast<float>(i * menu->itemHeight);
            // A clamped (very small) window may cut the panel short; never
            // paint a row outside it.
            if (iy < y0 || iy + static_cast<float>(menu->itemHeight) > y1) {
                continue;
            }
            if (i == menu->hovered && enabled) {
                SDL_FColor hl =
                    toFColor(resolveRgb(d.theme.selection, d.theme));
                hl.a = 0.85f;
                d.addSolidQuad(x0 + 1.0f, iy + 1.0f, x1 - 1.0f,
                               iy + static_cast<float>(menu->itemHeight) -
                                   1.0f,
                               hl);
            }
            const float textTop =
                iy + (static_cast<float>(menu->itemHeight) -
                      static_cast<float>(ch)) *
                         0.5f;
            drawLabel(labels[i], itemLeft, itemRight, textTop,
                      enabled ? fg : disabled);
        }
    }

    d.flush();
}

}  // namespace pt
