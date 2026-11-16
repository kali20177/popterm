// Renderer: owns the SDL texture, theme and shared batch, and composes the
// layer painters in the exact order the old monolithic draw() used.
#include <SDL3/SDL.h>

#include <algorithm>
#include <string>
#include <utility>

#include "core/GridGeometry.h"
#include "core/Types.h"
#include "render/FontSpec.h"
#include "render/GridPainter.h"
#include "render/ImagePainter.h"
#include "render/MarkerRailPainter.h"
#include "render/MenuPainter.h"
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
        images.shutdown();
        // The atlas only wraps the texture; drop its reference first.
        text.shutdown();
        if (atlasTexture) {
            SDL_DestroyTexture(atlasTexture);
            atlasTexture = nullptr;
        }
        atlasSize = 0;
        batch.clear();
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

    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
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
    if (impl_) impl_->theme = theme;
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

    d.batch.begin(d.renderer, d.atlasTexture, d.atlasSize, d.text.white());

    // Order is output: base fill, then every pane clipped to its own grid,
    // then dividers and the focused pane's border, then the UI overlays. Each
    // pane flushes its own batch before the clip changes; images are separate
    // SDL draw calls and must see the same clip.
    d.grid.paintBase(d.renderer, scene);

    for (const PaneScene& pane : scene.panes) {
        if (!pane.screen) continue;
        const int cols = pane.screen->cols();
        const int rows = pane.screen->rows();
        if (cols <= 0 || rows <= 0) continue;
        if (pane.rect.w <= 0 || pane.rect.h <= 0) continue;
        const GridGeometry grid =
            GridGeometry::forPane(pane.rect.x, pane.rect.y, cw, ch, cols,
                                  rows);
        const SDL_Rect clip{pane.rect.x, pane.rect.y, pane.rect.w,
                            pane.rect.h};
        SDL_SetRenderClipRect(d.renderer, &clip);
        d.grid.paint(d.batch, pane, grid, scene.focused);
        if (!pane.graphics.empty()) d.batch.flush();
        d.images.paint(d.renderer, pane, grid);
        d.batch.flush();
        SDL_SetRenderClipRect(d.renderer, nullptr);
    }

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

    d.batch.flush();
}

}  // namespace pt
