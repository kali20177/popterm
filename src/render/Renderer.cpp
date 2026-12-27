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
#include "core/Memory.h"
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

constexpr int kDefaultInitialAtlasSize = 256;
constexpr int kDefaultMaxAtlasSize = 2048;

// The atlas starts small for every density and grows only when the glyphs on
// screen actually need more room. A 2x display therefore no longer pays for a
// 2048-square texture up front; it grows from the same 256-square texture as
// 1x/1.25x when its larger glyphs fill it.
int initialAtlasSize(const FontSpec& font) {
    return font.atlasSize > 0 ? font.atlasSize : kDefaultInitialAtlasSize;
}

int maxAtlasSize(const FontSpec& font, int initial) {
    const int maxSize =
        font.maxAtlasSize > 0 ? font.maxAtlasSize : kDefaultMaxAtlasSize;
    return std::max(maxSize, initial);
}

}  // namespace

struct Renderer::Impl {
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* atlasTexture = nullptr;
    int atlasSize = 0;
    int atlasMaxSize = 0;
    // Growth happens inside draw() while the previous batch may already have
    // been flushed; keep the old texture alive until the next frame instead of
    // destroying a resource the renderer could still be sampling.
    std::vector<SDL_Texture*> retiredAtlasTextures;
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
        uint64_t screenEpoch = 0;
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
            if (screenEpoch != pane.screen->graphicsEpoch()) return false;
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
            screenEpoch = pane.screen->graphicsEpoch();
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

    bool paintFrame(const FrameScene& scene, const PixelSnap& snap,
                    bool hasBaseClip, const SDL_Rect& baseClip);

    void shutdown() {
        // Textures must die before the SDL_Renderer does.
        paneCache.clear();
        images.shutdown();
        destroyCornerMasks();
        reapRetiredAtlasTextures();
        // The atlas only wraps the texture; drop its reference first.
        text.shutdown();
        if (atlasTexture) {
            SDL_DestroyTexture(atlasTexture);
            atlasTexture = nullptr;
        }
        atlasSize = 0;
        atlasMaxSize = 0;
        batch.clear();
        renderer = nullptr;
        multiplyAlpha = SDL_BLENDMODE_INVALID;
        multiplySupported = false;
        warnedWindowEffects = false;
        themeRevision = 0;
    }

    void reapRetiredAtlasTextures() {
        if (retiredAtlasTextures.empty()) return;
        if (renderer) SDL_FlushRenderer(renderer);
        for (SDL_Texture* texture : retiredAtlasTextures) {
            if (texture) SDL_DestroyTexture(texture);
        }
        retiredAtlasTextures.clear();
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

    bool windowEffectsUnavailable() {
        if (!warnedWindowEffects) {
            warnedWindowEffects = true;
            const char* name = SDL_GetRendererName(renderer);
            logWarn("renderer: window opacity and rounded corners are "
                    "unavailable: {} lacks custom blend support",
                    name ? name : "this SDL renderer");
        }
        return false;
    }

    SDL_Texture* makeAtlasTexture(int size, std::string* err) {
        // RGBA32 == R,G,B,A byte order on disk; the atlas stores white +
        // alpha for coverage glyphs and real RGBA for colour emoji.
        SDL_Texture* texture = SDL_CreateTexture(
            renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, size,
            size);
        if (!texture) {
            if (err) *err = std::string("SDL_CreateTexture failed: ") +
                            SDL_GetError();
            return nullptr;
        }
        if (!SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND) ||
            !SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST)) {
            if (err) *err = std::string("SDL texture setup failed: ") +
                            SDL_GetError();
            SDL_DestroyTexture(texture);
            return nullptr;
        }
        return texture;
    }

    // Called after an attempted frame overflowed. Grows the texture while
    // below the cap, or re-packs the existing texture once at the cap so dead
    // glyph rects from evicted cache entries can be reclaimed. Returns false
    // only when the SDL texture itself could not be created or reset.
    bool growOrRepackAtlas() {
        if (atlasSize < atlasMaxSize) {
            const int next =
                atlasSize >= atlasMaxSize / 2 ? atlasMaxSize : atlasSize * 2;
            std::string error;
            SDL_Texture* nextTexture = makeAtlasTexture(next, &error);
            if (!nextTexture) {
                logWarn("renderer: glyph atlas growth to {} failed: {}", next,
                        error);
                return false;
            }
            if (auto bound = text.rebindAtlas(nextTexture, next); !bound) {
                logWarn("renderer: glyph atlas growth failed: {}",
                        bound.error().message);
                SDL_DestroyTexture(nextTexture);
                return false;
            }
            SDL_Texture* old = atlasTexture;
            atlasTexture = nextTexture;
            atlasSize = next;
            if (old) retiredAtlasTextures.push_back(old);
            return true;
        }
        if (auto bound = text.rebindAtlas(atlasTexture, atlasSize); !bound) {
            logWarn("renderer: glyph atlas repack failed: {}",
                    bound.error().message);
            return false;
        }
        return true;
    }
};

bool setLogicalPresentation(SDL_Renderer* renderer, int logicalW,
                            int logicalH) {
    if (!renderer || logicalW <= 0 || logicalH <= 0) return false;
    return SDL_SetRenderLogicalPresentation(renderer, logicalW, logicalH,
                                            SDL_LOGICAL_PRESENTATION_STRETCH);
}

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

    const int size = initialAtlasSize(font);
    impl_->atlasMaxSize = maxAtlasSize(font, size);

    std::string error;
    impl_->atlasTexture = impl_->makeAtlasTexture(size, &error);
    if (!impl_->atlasTexture) {
        impl_->shutdown();
        return fail(std::move(error));
    }
    impl_->atlasSize = size;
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
    d.reapRetiredAtlasTextures();
    const int size = initialAtlasSize(font);
    const int maxSize = maxAtlasSize(font, size);
    d.paneCache.clear();

    if (!d.atlasTexture || size != d.atlasSize) {
        d.text.detachAtlas();
        if (d.atlasTexture) {
            SDL_DestroyTexture(d.atlasTexture);
            d.atlasTexture = nullptr;
        }
        d.atlasSize = 0;
        std::string error;
        d.atlasTexture = d.makeAtlasTexture(size, &error);
        if (!d.atlasTexture) {
            return fail(std::move(error));
        }
        d.atlasSize = size;
    }
    d.atlasMaxSize = maxSize;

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

void Renderer::releaseIdleMemory() {
    if (!impl_) return;
    impl_->paneCache.clear();
    releaseCapacity(impl_->paneCache);
    impl_->batch.releaseCapacity();
    impl_->text.releaseIdleMemory();
}

int Renderer::cellWidth(TextSize size) const {
    return impl_ ? impl_->text.cellWidth(size) : 0;
}

int Renderer::cellHeight(TextSize size) const {
    return impl_ ? impl_->text.cellHeight(size) : 0;
}

int Renderer::atlasSize() const { return impl_ ? impl_->atlasSize : 0; }

bool Renderer::Impl::paintFrame(const FrameScene& scene,
                                const PixelSnap& snap, bool hasBaseClip,
                                const SDL_Rect& baseClip) {
    const int cw = text.cellWidth();
    const int ch = text.cellHeight();
    batch.begin(renderer, atlasTexture, atlasSize, text.white());
    text.beginFrame();

    // Base background is the only layer a fully covered or invisible frame
    // needs; the terminal grid, images and chrome stay unbuilt. Do not
    // reconcile the image cache against this empty pane list: the next
    // visible frame would have to recreate and re-upload every texture.
    grid.paintBase(renderer, scene);
    if (scene.contentHidden) return true;

    // Release textures for panes/tabs that are no longer visible before the
    // per-pane reconcile below runs.
    images.beginFrame(scene.panes);

    // Order is output: base fill, then every pane clipped to its own grid,
    // then dividers and the focused pane's border, then the UI overlays. Each
    // pane flushes its own batch before the clip changes; images are separate
    // SDL draw calls and must see the same clip.
    // Glyph snapping is scoped to the terminal grid: overlays keep their
    // logical layout and the default (unscaled) path is unchanged.
    text.setPixelScale(snap.scaleX, snap.scaleY);
    paneCache.resize(scene.panes.size());
    for (size_t paneIndex = 0; paneIndex < scene.panes.size(); ++paneIndex) {
        const PaneScene& pane = scene.panes[paneIndex];
        if (!pane.screen) continue;
        const int cols = pane.screen->cols();
        const int rows = pane.screen->rows();
        if (cols <= 0 || rows <= 0) continue;
        if (pane.rect.w <= 0 || pane.rect.h <= 0) continue;
        const GridGeometry geometry =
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
        SDL_SetRenderClipRect(renderer, &clip);

        CachedPane& cached = paneCache[paneIndex];
        if (!cached.planMatches(pane, scene.focused, cw, ch, themeRevision)) {
            cached.capturePlan(pane, scene.focused, cw, ch, themeRevision);
            this->grid.buildPlan(pane, scene.focused, cached.plan);
            cached.planValid = true;
        }
        const uint64_t atlasGen = text.atlasGeneration();
        if (cached.chunksMatch(snap, atlasGen)) {
            for (const QuadGeometry& chunk : cached.chunks) {
                if (chunk.vertices.empty()) continue;
                SDL_RenderGeometry(
                    renderer, atlasTexture, chunk.vertices.data(),
                    static_cast<int>(chunk.vertices.size()),
                    chunk.indices.data(),
                    static_cast<int>(chunk.indices.size()));
            }
            images.paint(renderer, pane, geometry);
            batch.flush();
        } else {
            cached.captureChunks(snap, atlasGen);
            batch.beginRecording(cached.chunks);
            this->grid.paintPlan(batch, cached.plan, geometry, snap);
            if (!pane.graphics.empty()) batch.flush();
            images.paint(renderer, pane, geometry);
            batch.flush();
            batch.finishRecording();
            // A glyph lookup during this build may have repacked the atlas,
            // moving the texel rectangles the recorded quads sample. Keep the
            // geometry for the frame already submitted, but rebuild next time.
            if (!text.atlasOverflowed() && text.atlasGeneration() == atlasGen) {
                cached.chunksValid = true;
            }
        }
        if (hasBaseClip) {
            SDL_SetRenderClipRect(renderer, &baseClip);
        } else {
            SDL_SetRenderClipRect(renderer, nullptr);
        }
    }
    text.setPixelScale(0.0f, 0.0f);

    // Dividers first, then the focus border: on a shared edge the focused
    // pane's 1 px frame wins over the divider's line. Each divider paints its
    // whole gutter as a faint band (the draggable area) and the 1 px line in
    // the middle, so the pane text stays clear of the line.
    if (!scene.dividers.empty()) {
        const SDL_FColor bg = toFColor(theme.resolve(theme.defaultBg));
        const SDL_FColor fg = toFColor(theme.resolve(theme.defaultFg));
        for (const PaneDivider& divider : scene.dividers) {
            const bool hovered = divider.splitId == scene.hoveredDivider;
            if (divider.band.w > 0 && divider.band.h > 0) {
                batch.addSolidQuad(
                    static_cast<float>(divider.band.x),
                    static_cast<float>(divider.band.y),
                    static_cast<float>(divider.band.x + divider.band.w),
                    static_cast<float>(divider.band.y + divider.band.h),
                    mixColor(bg, fg, hovered ? 0.16f : 0.06f));
            }
            if (divider.rect.w <= 0 || divider.rect.h <= 0) continue;
            batch.addSolidQuad(
                static_cast<float>(divider.rect.x),
                static_cast<float>(divider.rect.y),
                static_cast<float>(divider.rect.x + divider.rect.w),
                static_cast<float>(divider.rect.y + divider.rect.h),
                mixColor(bg, fg, hovered ? 0.35f : 0.18f));
        }
    }
    if (scene.focusBorder) {
        const SDL_FColor color = toFColor(theme.resolve(theme.cursor));
        const Rect* segments[4] = {&scene.focusBorder->left,
                                   &scene.focusBorder->top,
                                   &scene.focusBorder->right,
                                   &scene.focusBorder->bottom};
        for (const Rect* r : segments) {
            if (r->w <= 0 || r->h <= 0) continue;
            batch.addSolidQuad(static_cast<float>(r->x),
                                 static_cast<float>(r->y),
                                 static_cast<float>(r->x + r->w),
                                 static_cast<float>(r->y + r->h), color);
        }
    }

    if (scene.search) search.paint(batch, *scene.search);
    if (scene.scrollbar) scrollbar.paint(batch, *scene.scrollbar);
    if (scene.markerRail) markerRail.paint(batch, *scene.markerRail);
    if (scene.tabBar) tabBar.paint(batch, *scene.tabBar, scene.windowW);
    if (scene.menu) menu.paint(batch, *scene.menu);
    if (scene.railTooltip) railTooltip.paint(batch, *scene.railTooltip);

    if (scene.attention > 0.0f) {
        // The app-internal reminder: a bright inset border on every edge,
        // drawn after all other layers so it cannot be hidden by the terminal
        // or chrome. The cursor colour contrasts with the theme background,
        // matching the existing focus border.
        const float strength = std::clamp(scene.attention, 0.0f, 1.0f);
        SDL_FColor color = toFColor(theme.resolve(theme.cursor));
        color.a = strength;
        const float w = static_cast<float>(scene.windowW);
        const float h = static_cast<float>(scene.windowH);
        const float thickness = std::clamp(
            std::min(w, h) * 0.018f, 3.0f, 6.0f);
        batch.addSolidQuad(0.0f, 0.0f, w, thickness, color);
        batch.addSolidQuad(0.0f, h - thickness, w, h, color);
        batch.addSolidQuad(0.0f, 0.0f, thickness, h, color);
        batch.addSolidQuad(w - thickness, 0.0f, w, h, color);
    }

    return !text.atlasOverflowed();

}

void Renderer::draw(const FrameScene& scene) {
    if (!impl_) return;
    Impl& d = *impl_;
    if (!d.renderer || !d.atlasTexture) return;

    if (!d.text.cellWidth() || !d.text.cellHeight()) return;

    d.reapRetiredAtlasTextures();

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
    bool repackedAtMax = false;
    for (int attempt = 0;; ++attempt) {
        if (attempt > 0) {
            SDL_SetRenderClipRect(d.renderer,
                                  hasBaseClip ? &baseClip : nullptr);
        }
        if (d.paintFrame(scene, snap, hasBaseClip, baseClip)) {
            d.batch.flush();
            return;
        }

        // A glyph did not fit: the partial frame is unusable. Grow or re-pack
        // and redraw the whole scene so every quad sees the new atlas layout.
        const bool canRetry =
            d.atlasSize < d.atlasMaxSize || !repackedAtMax;
        if (!canRetry) {
            // Extreme case: a single frame needs more glyph pixels than the
            // maximum atlas holds. Keep the valid part of the frame rather
            // than looping forever.
            d.batch.flush();
            return;
        }
        if (d.atlasSize >= d.atlasMaxSize) repackedAtMax = true;
        d.batch.clear();
        if (!d.growOrRepackAtlas()) return;
    }
}

void Renderer::releaseImagesFor(const ScreenView* screen) {
    if (impl_) impl_->images.releaseScreen(screen);
}

bool Renderer::windowEffectsSupported() const {
    return impl_ && impl_->renderer && impl_->multiplySupported;
}

bool Renderer::applyWindowEffects(int w, int h, float opacity,
                                  int cornerRadius) {
    if (!impl_ || !impl_->renderer) return false;
    if (w <= 0 || h <= 0) return true;
    const int alphaByte = static_cast<int>(
        std::lround(std::clamp(opacity, 0.0f, 1.0f) * 255.0f));
    const int radius = effectiveCornerRadius(w, h, cornerRadius);
    if (alphaByte >= 255 && radius <= 0) {
        if (impl_->cornerMaskRadius != 0) impl_->destroyCornerMasks();
        return true;
    }
    const bool cornersOk = applyWindowCorners(w, h, cornerRadius);
    const bool opacityOk = applyWindowOpacity(w, h, opacity);
    return cornersOk && opacityOk;
}

bool Renderer::applyWindowCorners(int w, int h, int cornerRadius) {
    if (!impl_ || !impl_->renderer) return false;
    if (w <= 0 || h <= 0) return true;
    Impl& d = *impl_;
    const int radius = effectiveCornerRadius(w, h, cornerRadius);
    if (radius <= 0) {
        if (d.cornerMaskRadius != 0) d.destroyCornerMasks();
        return true;
    }
    if (!d.multiplySupported) return d.windowEffectsUnavailable();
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
    return true;
}

bool Renderer::applyWindowOpacity(int w, int h, float opacity) {
    if (!impl_ || !impl_->renderer) return false;
    if (w <= 0 || h <= 0) return true;
    Impl& d = *impl_;
    const int alphaByte = static_cast<int>(
        std::lround(std::clamp(opacity, 0.0f, 1.0f) * 255.0f));
    if (alphaByte >= 255) return true;
    if (!d.multiplySupported) return d.windowEffectsUnavailable();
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
    return true;
}

}  // namespace pt
