// Shared painting primitives: the per-frame scene description and the single
// vertex/index batch every painter appends to.
//
// The painters never own SDL state: Renderer owns the renderer, atlas texture
// and theme, and passes them in. One QuadBatch per frame keeps the geometry
// layers in a single SDL_RenderGeometry call; ImagePainter's own textures split
// the frame into at most two (grid before the images, overlays after).
#pragma once

#include <cstddef>
#include <span>
#include <vector>

#include <SDL3/SDL.h>

#include "core/PaneTree.h"
#include "core/Rail.h"
#include "core/Scrollbar.h"
#include "core/TabBarLayout.h"
#include "core/Types.h"
#include "render/GlyphAtlas.h"
#include "term/ScreenView.h"

namespace pt {

// One split pane's grid layer. The app builds one per visible pane; only the
// focused pane carries the cursor, preedit, selection and link decoration.
struct PaneScene {
    const ScreenView* screen = nullptr;
    Rect rect;       // exact grid rect in window points
    int cols = 0;    // whole cells the rect holds
    int rows = 0;
    bool focused = false;
    const SelRange* selection = nullptr;
    bool cursorVisible = true;
    const PreeditOverlay* preedit = nullptr;
    // Hovered link, if any. Drawn above selection/search but below glyphs.
    const LinkHighlight* link = nullptr;
    // Search highlights in this pane's display rows. The focused pane owns
    // the search, so other panes leave the span empty.
    std::span<const SearchHighlight> searchHighlights;
    // Kitty/sixel placements for this pane. An empty span draws nothing but
    // still lets the painter release textures for deleted images.
    std::span<const GraphicPlacement> graphics;
};

// Everything one frame needs. Renderer::draw takes this instead of a dozen
// positional arguments, so adding a layer cannot silently shift another
// layer's parameters.
struct FrameScene {
    int windowW = 0;
    int windowH = 0;
    // Logical-to-backing-pixel scale of the render target. 0 disables pixel
    // snapping, keeping default/test scenes identical to unsnapped drawing;
    // the app fills in the measured scale so fractional displays can align
    // the terminal grid and glyphs to physical pixels.
    float pixelScaleX = 0.0f;
    float pixelScaleY = 0.0f;
    bool focused = false;
    // Visible panes of the active tab, in tree order. The renderer clips each
    // one to its own grid rect.
    std::span<const PaneScene> panes;
    // Split dividers (a gutter band plus a 1 px line) and the focused pane's
    // 1 px border. The divider whose split id equals `hoveredDivider` is drawn
    // highlighted.
    std::span<const PaneDivider> dividers;
    int hoveredDivider = 0;
    const PaneBorderRects* focusBorder = nullptr;
    const MenuOverlay* menu = nullptr;
    const TabBarOverlay* tabBar = nullptr;
    // Focused pane's chrome. Rects are absolute window points; the search
    // highlights live in the focused pane's PaneScene.
    const SearchOverlay* search = nullptr;
    const ScrollbarOverlay* scrollbar = nullptr;
    const MarkerRailOverlay* markerRail = nullptr;
    // Hover preview for one hovered rail dash, when a dash is hovered. The
    // topmost panel of the frame: drawn after the tab strip and the context
    // menu, so a floating preview never hides behind other chrome.
    const RailTooltip* railTooltip = nullptr;
    // Transient in-app attention reminder (visual bell / notification
    // fallback). 0 = off; 0..1 is the border strength. Painted topmost around
    // the whole window, so it stays visible on borderless windows where a
    // taskbar/title-bar flash may be ignored.
    float attention = 0.0f;
    // True while the whole scene is transparent, clipped away, or covered by
    // the animation background/placeholder. Renderer then paints only the
    // base background and skips the terminal grids, chrome and images.
    bool contentHidden = false;
};

SDL_FColor toFColor(uint32_t rgb);

// Dim text: halfway between the foreground and the cell background.
SDL_FColor halfBlend(const SDL_FColor& fg, const SDL_FColor& bg);

// Linear mix for tab-strip and menu chrome. Alpha is always 1: both surfaces
// are opaque and only their RGB is blended.
SDL_FColor mixColor(const SDL_FColor& a, const SDL_FColor& b, float t);

// One flush-sized piece of batch geometry. Cached terminal layers keep the
// chunks as drawn so replaying them skips both cell scanning and allocations.
struct QuadGeometry {
    std::vector<SDL_Vertex> vertices;
    std::vector<int> indices;
};

// The single vertex/index sink for a frame. Painters only describe geometry;
// the batch owns the SDL_Vertex layout, the white-texel sampling and the
// flush, so no painter duplicates the quad/index bookkeeping.
class QuadBatch {
public:
    // Binds the frame's renderer and atlas, remembers where solid quads sample
    // and clears any previous frame.
    void begin(SDL_Renderer* renderer, SDL_Texture* atlasTexture, int atlasSize,
               const AtlasRect& white);

    // Captures every flush into `chunks` instead of discarding the geometry.
    // Existing chunks supply buffer capacity in order, so repeated builds
    // reuse their vector storage. Must be paired with finishRecording().
    void beginRecording(std::vector<QuadGeometry>& chunks);
    void finishRecording();

    // Updates the white-texel sample after the glyph atlas was rebound or
    // re-packed between draws.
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
    // Drops the vertex/index storage after the frame, for hidden/idle memory
    // reclaim. The next begin() re-reserves it; never call mid-frame.
    void releaseCapacity();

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
    std::vector<QuadGeometry>* recording_ = nullptr;
    size_t recordingNext_ = 0;
};

}  // namespace pt
