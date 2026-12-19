// Renderer: owns the SDL texture, theme and shared batch, and composes the
// layer painters in the exact order the old monolithic draw() used.
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "core/GridGeometry.h"
#include "core/Log.h"
#include "core/PixelDensity.h"
#include "core/Types.h"
#include "render/FontSpec.h"
#include "render/GridPainter.h"
#include "render/ImagePainter.h"
#include "render/MarkerRailPainter.h"
#include "render/MenuPainter.h"
#include "render/PaintMath.h"
#include "render/RailTooltipPainter.h"
#include "render/SearchPainter.h"
#include "render/ScrollbarPainter.h"
#include "render/Renderer.h"
#include "render/TabBarPainter.h"
#include "render/TextPainter.h"

namespace pt {
namespace {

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
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* atlasTexture = nullptr;
    int atlasSize = 0;
    Theme theme{};
    // Custom ADD blend: dstRGB = dstRGB * srcA, dstA = dstA * srcA. Used with
    // a solid rect for frame opacity and with coverage tiles for corner masks.
    SDL_BlendMode multiplyAlpha = SDL_BLENDMODE_INVALID;
    bool multiplySupported = false;
    bool warnedWindowEffects = false;
    std::array<SDL_Texture*, 4> cornerMasks{};
    int cornerMaskRadius = 0;
    uint64_t themeRevision = 0;

    // One pane's cached grid. The scale-independent paint plan survives a
    // window-size animation; the snapped geometry chunks are reused until the
    // backing scale or atlas generation changes.
    struct CachedPane {
        bool planValid = false;
        const ScreenView* screen = nullptr;
        uint64_t damageGeneration = 0;
        int screenCols = 0;
        int screenRows = 0;
        Rect rect{};
        int cols = 0;
        int rows = 0;
        bool windowFocused = false;
        bool paneFocused = false;
        bool cursorVisible = true;
        bool hasSelection = false;
        SelRange selection{};
        bool hasPreedit = false;
        PreeditOverlay preedit{};
        bool hasLink = false;
        LinkHighlight link{};
        std::vector<SearchHighlight> searchHighlights;
        int cellW = 0;
        int cellH = 0;
        uint64_t themeRevision = 0;
        GridPaintPlan plan;
        bool chunksValid = false;
        float chunksScaleX = 0.0f;
        float chunksScaleY = 0.0f;
        uint64_t chunksAtlasGeneration = 0;
        std::vector<QuadGeometry> chunks;

        bool planMatches(const PaneScene& pane, bool windowFocusedIn, int cw,
                         int ch, uint64_t themeRev) const {
            if (!planValid || screen != pane.screen) return false;
            if (damageGeneration != pane.screen->damageGeneration()) return false;
            if (screenCols != pane.screen->cols() ||
                screenRows != pane.screen->rows()) {
                return false;
            }
            if (rect != pane.rect || cols != pane.cols || rows != pane.rows ||
                cellW != cw || cellH != ch) {
                return false;
            }
            if (windowFocused != windowFocusedIn ||
                paneFocused != pane.focused ||
                cursorVisible != pane.cursorVisible ||
                themeRevision != themeRev) {
                return false;
            }
            const bool selectionNow = pane.selection != nullptr;
            if (hasSelection != selectionNow) return false;
            if (pane.selection &&
                (selection.startX != pane.selection->startX ||
                 selection.startY != pane.selection->startY ||
                 selection.endX != pane.selection->endX ||
                 selection.endY != pane.selection->endY)) {
                return false;
            }
            const bool preeditNow = pane.preedit != nullptr;
            if (hasPreedit != preeditNow) return false;
            if (pane.preedit &&
                (preedit.x != pane.preedit->x ||
                 preedit.y != pane.preedit->y ||
                 preedit.text != pane.preedit->text)) {
                return false;
            }
            const bool linkNow = pane.link != nullptr;
            if (hasLink != linkNow) return false;
            if (pane.link &&
                (link.row != pane.link->row ||
                 link.startCol != pane.link->startCol ||
                 link.endCol != pane.link->endCol)) {
                return false;
            }
            if (searchHighlights.size() != pane.searchHighlights.size()) {
                return false;
            }
            for (size_t i = 0; i < searchHighlights.size(); ++i) {
                const SearchHighlight& a = searchHighlights[i];
                const SearchHighlight& b = pane.searchHighlights[i];
                if (a.row != b.row || a.startCol != b.startCol ||
                    a.endCol != b.endCol || a.current != b.current) {
                    return false;
                }
            }
            return true;
        }

        void capturePlan(const PaneScene& pane, bool windowFocusedIn, int cw,
                         int ch, uint64_t themeRev) {
            planValid = false;
            chunksValid = false;
            screen = pane.screen;
            damageGeneration = pane.screen->damageGeneration();
            screenCols = pane.screen->cols();
            screenRows = pane.screen->rows();
            rect = pane.rect;
            cols = pane.cols;
            rows = pane.rows;
            windowFocused = windowFocusedIn;
            paneFocused = pane.focused;
            cursorVisible = pane.cursorVisible;
            hasSelection = pane.selection != nullptr;
            if (pane.selection) selection = *pane.selection;
            hasPreedit = pane.preedit != nullptr;
            if (pane.preedit) {
                preedit.x = pane.preedit->x;
                preedit.y = pane.preedit->y;
                preedit.text = pane.preedit->text;
            } else {
                preedit.text.clear();
            }
            hasLink = pane.link != nullptr;
            if (pane.link) link = *pane.link;
            searchHighlights.assign(pane.searchHighlights.begin(),
                                    pane.searchHighlights.end());
            cellW = cw;
            cellH = ch;
            themeRevision = themeRev;
        }

        bool chunksMatch(const PixelSnap& snap, uint64_t atlasGen) const {
            return chunksValid && chunksScaleX == snap.scaleX &&
                   chunksScaleY == snap.scaleY &&
                   chunksAtlasGeneration == atlasGen;
        }

        void captureChunks(const PixelSnap& snap, uint64_t atlasGen) {
            chunksValid = false;
            chunksScaleX = snap.scaleX;
            chunksScaleY = snap.scaleY;
            chunksAtlasGeneration = atlasGen;
        }
    };
    std::vector<CachedPane> paneCache;

    // Declaration order matters: the painters hold references to text and
    // theme, both declared before them and never replaced (theme is assigned
    // in place by setTheme).
    TextPainter text;
    QuadBatch batch;
    GridPainter grid{text, theme};
    TabBarPainter tabBar{text, theme};
    MenuPainter menu{text, theme};
    SearchPainter search{text, theme};
    ScrollbarPainter scrollbar{theme};
    MarkerRailPainter markerRail{theme};
    RailTooltipPainter railTooltip{text, theme};
    ImagePainter images;

    ~Impl() { shutdown(); }

    void shutdown() {
        // Textures must die before the SDL_Renderer does.
        paneCache.clear();
        images.shutdown();
        destroyCornerMasks();
        // The atlas only wraps the texture; drop its reference first.
        text.shutdown();
        if (atlasTexture) {
            SDL_DestroyTexture(atlasTexture);
            atlasTexture = nullptr;
        }
        atlasSize = 0;
        batch.clear();
        renderer = nullptr;
        multiplyAlpha = SDL_BLENDMODE_INVALID;
        multiplySupported = false;
        warnedWindowEffects = false;
        themeRevision = 0;
    }

    void destroyCornerMasks() {
        for (SDL_Texture*& mask : cornerMasks) {
            if (mask) {
                SDL_DestroyTexture(mask);
                mask = nullptr;
            }
        }
        cornerMaskRadius = 0;
    }

    bool ensureCornerMasks(int radius) {
        if (radius <= 0) {
            destroyCornerMasks();
            return true;
        }
        if (cornerMaskRadius == radius) return true;
        destroyCornerMasks();
        const auto side = static_cast<size_t>(radius);
        std::vector<unsigned char> pixels(side * side * 4);
        for (int corner = 0; corner < 4; ++corner) {
            for (int y = 0; y < radius; ++y) {
                for (int x = 0; x < radius; ++x) {
                    const size_t i =
                        (static_cast<size_t>(y) * side +
                         static_cast<size_t>(x)) * 4;
                    pixels[i + 0] = 255;
                    pixels[i + 1] = 255;
                    pixels[i + 2] = 255;
                    pixels[i + 3] =
                        cornerMaskCoverage(corner, radius, x, y);
                }
            }
            SDL_Texture* tex = SDL_CreateTexture(
                renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC,
                radius, radius);
            if (!tex ||
                !SDL_UpdateTexture(tex, nullptr, pixels.data(),
                                   radius * 4) ||
                !SDL_SetTextureBlendMode(tex, multiplyAlpha) ||
                !SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR)) {
                if (tex) SDL_DestroyTexture(tex);
                destroyCornerMasks();
                return false;
            }
            cornerMasks[static_cast<size_t>(corner)] = tex;
        }
        cornerMaskRadius = radius;
        return true;
    }

    void warnWindowEffects(const char* what) {
        if (warnedWindowEffects) return;
        warnedWindowEffects = true;
        const char* error = SDL_GetError();
        logWarn("renderer: {} (SDL: {})", what,
                error && *error ? error : "unknown error");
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
        return true;
    }
};

Renderer::Renderer() : impl_(std::make_unique<Impl>()) {}

Renderer::~Renderer() = default;

Result<void> Renderer::init(SDL_Renderer* renderer, const FontSpec& font,
                            const Theme& theme) {
    if (!impl_) impl_ = std::make_unique<Impl>();
    impl_->shutdown();

    if (!renderer) return fail("Renderer::init: null SDL_Renderer");

    impl_->renderer = renderer;
    impl_->theme = theme;
    ++impl_->themeRevision;

    const int size = effectiveAtlasSize(font);

    std::string error;
    if (!impl_->createAtlasTexture(size, &error)) {
        impl_->shutdown();
        return fail(std::move(error));
    }
    if (auto textResult = impl_->text.init(impl_->atlasTexture, size, font);
        !textResult) {
        impl_->shutdown();
        return fail(textResult.error().message, textResult.error().code);
    }

    // Probe the custom blend once. OpenGL/GLES support it; the software
    // renderer rejects it and sets an error, so clear that after the probe to
    // keep it from leaking into callers' SDL_GetError checks.
    Impl& d = *impl_;
    d.multiplyAlpha = SDL_ComposeCustomBlendMode(
        SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_SRC_ALPHA,
        SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ZERO,
        SDL_BLENDFACTOR_SRC_ALPHA, SDL_BLENDOPERATION_ADD);
    const bool drawBlendOk =
        SDL_SetRenderDrawBlendMode(renderer, d.multiplyAlpha);
    bool textureBlendOk = false;
    if (drawBlendOk) {
        SDL_Texture* probe = SDL_CreateTexture(
            renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 1, 1);
        textureBlendOk =
            probe && SDL_SetTextureBlendMode(probe, d.multiplyAlpha);
        if (probe) SDL_DestroyTexture(probe);
    }
    SDL_ClearError();
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    d.multiplySupported = drawBlendOk && textureBlendOk;
    return {};
}

void Renderer::shutdown() {
    if (impl_) impl_->shutdown();
}

Result<void> Renderer::setFont(const FontSpec& font) {
    if (!impl_ || !impl_->renderer) {
        return fail("Renderer::setFont: renderer is not initialised");
    }

    Impl& d = *impl_;
    d.paneCache.clear();
    const int size = effectiveAtlasSize(font);

    if (!d.atlasTexture || size != d.atlasSize) {
        d.text.detachAtlas();
        if (d.atlasTexture) {
            SDL_DestroyTexture(d.atlasTexture);
            d.atlasTexture = nullptr;
        }
        d.atlasSize = 0;
        std::string error;
        if (!d.createAtlasTexture(size, &error)) {
            return fail(std::move(error));
        }
    }

    return d.text.setFont(d.atlasTexture, d.atlasSize, font);
}

void Renderer::setTheme(const Theme& theme) {
    // Painters hold a reference to this member, so assigning in place is what
    // makes a theme change visible to them.
    if (impl_) {
        impl_->theme = theme;
        ++impl_->themeRevision;
    }
}

int Renderer::cellWidth() const { return impl_ ? impl_->text.cellWidth() : 0; }

int Renderer::cellHeight() const {
    return impl_ ? impl_->text.cellHeight() : 0;
}

void Renderer::draw(const FrameScene& scene) {
    if (!impl_) return;
    Impl& d = *impl_;
    if (!d.renderer || !d.atlasTexture) return;

    const int cw = d.text.cellWidth();
    const int ch = d.text.cellHeight();
    if (cw <= 0 || ch <= 0) return;

    // Base background is the only layer a fully covered or invisible frame
    // needs; the terminal grid, images and all chrome stay unbuilt.
    d.grid.paintBase(d.renderer, scene);
    if (scene.contentHidden) return;

    d.batch.begin(d.renderer, d.atlasTexture, d.atlasSize, d.text.white());

    // The app may already have set a whole-frame clip (wipe reveal or crt
    // tube band). Keep it as the base clip: each pane uses the intersection
    // with its own rect and restores the base clip instead of clearing it, so
    // later panes and every overlay stay inside the transition's reveal.
    SDL_Rect baseClip{};
    bool hasBaseClip = SDL_RenderClipEnabled(d.renderer);
    if (hasBaseClip && !SDL_GetRenderClipRect(d.renderer, &baseClip)) {
        hasBaseClip = false;
        SDL_ClearError();
    }

    const PixelSnap snap{scene.pixelScaleX, scene.pixelScaleY};

    // Order is output: base fill, then every pane clipped to its own grid,
    // then dividers and the focused pane's border, then the UI overlays. Each
    // pane flushes its own batch before the clip changes; images are separate
    // SDL draw calls and must see the same clip.

    // Glyph snapping is scoped to the terminal grid: overlays keep their
    // logical layout and the default (unscaled) path is unchanged.
    d.text.setPixelScale(snap.scaleX, snap.scaleY);
    if (d.paneCache.size() < scene.panes.size()) {
        d.paneCache.resize(scene.panes.size());
    }
    for (size_t paneIndex = 0; paneIndex < scene.panes.size(); ++paneIndex) {
        const PaneScene& pane = scene.panes[paneIndex];
        if (!pane.screen) continue;
        const int cols = pane.screen->cols();
        const int rows = pane.screen->rows();
        if (cols <= 0 || rows <= 0) continue;
        if (pane.rect.w <= 0 || pane.rect.h <= 0) continue;
        const GridGeometry grid =
            GridGeometry::forPane(pane.rect.x, pane.rect.y, cw, ch, cols,
                                  rows);
        Rect visible = pane.rect;
        if (hasBaseClip) {
            visible = intersectRect(
                Rect{baseClip.x, baseClip.y, baseClip.w, baseClip.h}, visible);
        }
        // SDL converts a logical clip rect to pixels with floor(left) and
        // ceil(size). At a fractional scale the snapped last cell can reach
        // one physical pixel past round(right)-floor(left), which ceil(size)
        // would cut off; widen the logical clip just enough to cover the
        // snapped grid edge. Disabled/integer scales leave the clip intact.
        int clipW = visible.w;
        int clipH = visible.h;
        if (!hasBaseClip && snap.scaleX > 0.0f && snap.scaleY > 0.0f) {
            const auto coverRight = [](int start, int length, float scale) {
                const int pixelStart =
                    static_cast<int>(std::floor(start * scale));
                const int pixelEnd =
                    static_cast<int>(std::lround((start + length) * scale));
                const int needed = pixelEnd - pixelStart;
                if (needed <= 0) return length;
                const int cover = static_cast<int>(
                    std::ceil(static_cast<double>(needed) /
                                  static_cast<double>(scale) -
                              1e-6));
                return std::max(length, cover);
            };
            clipW = coverRight(visible.x, visible.w, snap.scaleX);
            clipH = coverRight(visible.y, visible.h, snap.scaleY);
        }
        const SDL_Rect clip{visible.x, visible.y, clipW, clipH};
        SDL_SetRenderClipRect(d.renderer, &clip);

        Impl::CachedPane& cached = d.paneCache[paneIndex];
        if (!cached.planMatches(pane, scene.focused, cw, ch,
                                d.themeRevision)) {
            cached.capturePlan(pane, scene.focused, cw, ch,
                               d.themeRevision);
            d.grid.buildPlan(pane, scene.focused, cached.plan);
            cached.planValid = true;
        }
        const uint64_t atlasGen = d.text.atlasGeneration();
        if (cached.chunksMatch(snap, atlasGen)) {
            for (const QuadGeometry& chunk : cached.chunks) {
                if (chunk.vertices.empty()) continue;
                SDL_RenderGeometry(
                    d.renderer, d.atlasTexture, chunk.vertices.data(),
                    static_cast<int>(chunk.vertices.size()),
                    chunk.indices.data(),
                    static_cast<int>(chunk.indices.size()));
            }
            d.images.paint(d.renderer, pane, grid);
            d.batch.flush();
        } else {
            cached.captureChunks(snap, atlasGen);
            d.batch.beginRecording(cached.chunks);
            d.grid.paintPlan(d.batch, cached.plan, grid, snap);
            if (!pane.graphics.empty()) d.batch.flush();
            d.images.paint(d.renderer, pane, grid);
            d.batch.flush();
            d.batch.finishRecording();
            // A glyph lookup during this build may have repacked the atlas,
            // moving the texel rectangles the recorded quads sample. Keep the
            // geometry for the frame already submitted, but rebuild next time.
            if (d.text.atlasGeneration() == atlasGen) cached.chunksValid = true;
        }
        if (hasBaseClip) {
            SDL_SetRenderClipRect(d.renderer, &baseClip);
        } else {
            SDL_SetRenderClipRect(d.renderer, nullptr);
        }
    }
    d.text.setPixelScale(0.0f, 0.0f);

    // Dividers first, then the focus border: on a shared edge the focused
    // pane's 1 px frame wins over the divider's line. Each divider paints its
    // whole gutter as a faint band (the draggable area) and the 1 px line in
    // the middle, so the pane text stays clear of the line.
    if (!scene.dividers.empty()) {
        const SDL_FColor bg = toFColor(d.theme.resolve(d.theme.defaultBg));
        const SDL_FColor fg = toFColor(d.theme.resolve(d.theme.defaultFg));
        for (const PaneDivider& divider : scene.dividers) {
            const bool hovered = divider.splitId == scene.hoveredDivider;
            if (divider.band.w > 0 && divider.band.h > 0) {
                d.batch.addSolidQuad(
                    static_cast<float>(divider.band.x),
                    static_cast<float>(divider.band.y),
                    static_cast<float>(divider.band.x + divider.band.w),
                    static_cast<float>(divider.band.y + divider.band.h),
                    mixColor(bg, fg, hovered ? 0.16f : 0.06f));
            }
            if (divider.rect.w <= 0 || divider.rect.h <= 0) continue;
            d.batch.addSolidQuad(
                static_cast<float>(divider.rect.x),
                static_cast<float>(divider.rect.y),
                static_cast<float>(divider.rect.x + divider.rect.w),
                static_cast<float>(divider.rect.y + divider.rect.h),
                mixColor(bg, fg, hovered ? 0.35f : 0.18f));
        }
    }
    if (scene.focusBorder) {
        const SDL_FColor color = toFColor(d.theme.resolve(d.theme.cursor));
        const Rect* segments[4] = {&scene.focusBorder->left,
                                   &scene.focusBorder->top,
                                   &scene.focusBorder->right,
                                   &scene.focusBorder->bottom};
        for (const Rect* r : segments) {
            if (r->w <= 0 || r->h <= 0) continue;
            d.batch.addSolidQuad(static_cast<float>(r->x),
                                 static_cast<float>(r->y),
                                 static_cast<float>(r->x + r->w),
                                 static_cast<float>(r->y + r->h), color);
        }
    }

    if (scene.search) d.search.paint(d.batch, *scene.search);
    if (scene.scrollbar) d.scrollbar.paint(d.batch, *scene.scrollbar);
    if (scene.markerRail) d.markerRail.paint(d.batch, *scene.markerRail);
    if (scene.tabBar) d.tabBar.paint(d.batch, *scene.tabBar, scene.windowW);
    if (scene.menu) d.menu.paint(d.batch, *scene.menu);
    if (scene.railTooltip) d.railTooltip.paint(d.batch, *scene.railTooltip);

    if (scene.attention > 0.0f) {
        // The app-internal reminder: a bright inset border on every edge,
        // drawn after all other layers so it cannot be hidden by the terminal
        // or chrome. The cursor colour contrasts with the theme background,
        // matching the existing focus border.
        const float strength = std::clamp(scene.attention, 0.0f, 1.0f);
        SDL_FColor color = toFColor(d.theme.resolve(d.theme.cursor));
        color.a = strength;
        const float w = static_cast<float>(scene.windowW);
        const float h = static_cast<float>(scene.windowH);
        const float thickness = std::clamp(
            std::min(w, h) * 0.018f, 3.0f, 6.0f);
        d.batch.addSolidQuad(0.0f, 0.0f, w, thickness, color);
        d.batch.addSolidQuad(0.0f, h - thickness, w, h, color);
        d.batch.addSolidQuad(0.0f, 0.0f, thickness, h, color);
        d.batch.addSolidQuad(w - thickness, 0.0f, w, h, color);
    }

    d.batch.flush();
}

bool Renderer::windowEffectsSupported() const {
    return impl_ && impl_->renderer && impl_->multiplySupported;
}

bool Renderer::applyWindowEffects(int w, int h, float opacity,
                                  int cornerRadius) {
    if (!impl_ || !impl_->renderer) return false;
    if (w <= 0 || h <= 0) return true;
    Impl& d = *impl_;
    const int alphaByte = static_cast<int>(
        std::lround(std::clamp(opacity, 0.0f, 1.0f) * 255.0f));
    const int radius = effectiveCornerRadius(w, h, cornerRadius);
    const bool needAlpha = alphaByte < 255;
    const bool needCorners = radius > 0;
    if (!needAlpha && !needCorners) {
        if (d.cornerMaskRadius != 0) d.destroyCornerMasks();
        return true;
    }
    if (!d.multiplySupported) {
        if (!d.warnedWindowEffects) {
            d.warnedWindowEffects = true;
            const char* name = SDL_GetRendererName(d.renderer);
            logWarn("renderer: window opacity and rounded corners are "
                    "unavailable: {} lacks custom blend support",
                    name ? name : "this SDL renderer");
        }
        return false;
    }

    if (needAlpha) {
        if (!SDL_SetRenderDrawBlendMode(d.renderer, d.multiplyAlpha)) {
            d.warnWindowEffects("window opacity blend setup failed");
            return false;
        }
        const SDL_FRect full{0.0f, 0.0f, static_cast<float>(w),
                             static_cast<float>(h)};
        const bool ok =
            SDL_SetRenderDrawColor(d.renderer, 255, 255, 255,
                                   static_cast<Uint8>(alphaByte)) &&
            SDL_RenderFillRect(d.renderer, &full);
        SDL_SetRenderDrawBlendMode(d.renderer, SDL_BLENDMODE_BLEND);
        if (!ok) {
            d.warnWindowEffects("window opacity blend failed");
            return false;
        }
    }

    if (needCorners) {
        if (!d.ensureCornerMasks(radius)) {
            d.warnWindowEffects("corner mask texture setup failed");
            return false;
        }
        const float r = static_cast<float>(radius);
        const SDL_FRect rects[4] = {
            {0.0f, 0.0f, r, r},
            {static_cast<float>(w) - r, 0.0f, r, r},
            {0.0f, static_cast<float>(h) - r, r, r},
            {static_cast<float>(w) - r, static_cast<float>(h) - r, r, r},
        };
        for (int corner = 0; corner < 4; ++corner) {
            if (!SDL_RenderTexture(
                    d.renderer,
                    d.cornerMasks[static_cast<size_t>(corner)], nullptr,
                    &rects[corner])) {
                d.warnWindowEffects("corner mask draw failed");
                return false;
            }
        }
    }
    return true;
}

}  // namespace pt
