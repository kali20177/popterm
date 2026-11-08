// Shared painting primitives: the per-frame scene description and the single
// vertex/index batch every painter appends to.
//
// The painters never own SDL state: Renderer owns the renderer, atlas texture
// and theme, and passes them in. One QuadBatch per frame keeps the geometry
// layers in a single SDL_RenderGeometry call; ImagePainter's own textures split
// the frame into at most two (grid before the images, overlays after).
#pragma once

#include <span>
#include <vector>

#include <SDL3/SDL.h>

#include "core/Rail.h"
#include "core/Scrollbar.h"
#include "core/TabBarLayout.h"
#include "core/Types.h"
#include "render/GlyphAtlas.h"
#include "term/ScreenView.h"

namespace pt {

// Everything one frame needs. Renderer::draw takes this instead of ten
// positional arguments, so adding a layer cannot silently shift another
// layer's parameters.
struct FrameScene {
    const ScreenView* screen = nullptr;
    int windowW = 0;
    int windowH = 0;
    int padding = 0;
    bool focused = false;
    const SelRange* selection = nullptr;
    bool cursorVisible = true;
    const PreeditOverlay* preedit = nullptr;
    const MenuOverlay* menu = nullptr;
    const TabBarOverlay* tabBar = nullptr;
    // Search layer. Highlights are display coordinates sorted by row (App
    // builds them from the match list), so GridPainter can walk them once per
    // row instead of scanning every match for every row.
    const SearchOverlay* search = nullptr;
    std::span<const SearchHighlight> searchHighlights;
    // Hovered link, if any. Drawn above selection/search but below glyphs.
    const LinkHighlight* link = nullptr;
    // Scrollback scrollbar, when the bar is visible. Drawn after the grid and
    // the search panel so it stays on top, and before the context menu.
    const ScrollbarOverlay* scrollbar = nullptr;
    // Left marker rail (OSC 133 command marks), when the overlay reports
    // visible. Same chrome layer as the scrollbar: drawn right after it,
    // before the tab strip and the context menu.
    const MarkerRailOverlay* markerRail = nullptr;
    // Hover preview for one hovered rail dash, when a dash is hovered. The
    // topmost panel of the frame: drawn after the tab strip and the context
    // menu, so a floating preview never hides behind other chrome.
    const RailTooltip* railTooltip = nullptr;
    // Kitty/sixel placements. The pixels come from screen->graphic(id);
    // ImagePainter sorts them by z and draws them above the grid, below the
    // search panel, scrollbar, tab strip and context menu. An empty span draws
    // nothing but still lets the painter release textures for deleted images.
    std::span<const GraphicPlacement> graphics;
};

SDL_FColor toFColor(uint32_t rgb);

// Dim text: halfway between the foreground and the cell background.
SDL_FColor halfBlend(const SDL_FColor& fg, const SDL_FColor& bg);

// Linear mix for tab-strip and menu chrome. Alpha is always 1: both surfaces
// are opaque and only their RGB is blended.
SDL_FColor mixColor(const SDL_FColor& a, const SDL_FColor& b, float t);

// The single vertex/index sink for a frame. Painters only describe geometry;
// the batch owns the SDL_Vertex layout, the white-texel sampling and the
// flush, so no painter duplicates the quad/index bookkeeping.
class QuadBatch {
public:
    // Binds the frame's renderer and atlas, remembers where solid quads sample
    // and clears any previous frame.
    void begin(SDL_Renderer* renderer, SDL_Texture* atlasTexture, int atlasSize,
               const AtlasRect& white);

    // The glyph atlas re-packs itself when full; its new white texel must be
    // picked up by the solid quads drawn after the re-pack.
    void setWhite(const AtlasRect& white, int atlasSize);

    void addQuad(float x0, float y0, float x1, float y1,
                 const SDL_FColor& color, float u0, float v0, float u1,
                 float v1);
    void addSolidQuad(float x0, float y0, float x1, float y1,
                      const SDL_FColor& color);
    // Shared floating-panel chrome: a 3px offset drop shadow, the opaque
    // panel, then a 1px border on all four edges. The search bar and the
    // context menu draw this identical stack.
    void addPanel(float x0, float y0, float x1, float y1,
                  const SDL_FColor& panel, const SDL_FColor& border);
    // Arbitrary convex quad (used for rotated gear teeth).
    void addPoly4(const float xs[4], const float ys[4], const SDL_FColor& c);
    void addDisc(float cx, float cy, float radius, int segments,
                 const SDL_FColor& color);

    void flush();
    void clear();

private:
    void flushIfFull();
    float whiteU() const;
    float whiteV() const;

    std::vector<SDL_Vertex> vertices_;
    std::vector<int> indices_;
    SDL_Renderer* renderer_ = nullptr;
    SDL_Texture* atlasTexture_ = nullptr;
    int atlasSize_ = 0;
    AtlasRect white_{};
};

}  // namespace pt
