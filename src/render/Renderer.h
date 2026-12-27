// Terminal renderer: FreeType glyphs -> A8 atlas -> SDL_RenderGeometry batches.
//
// No window-sized offscreen textures: draw straight to the window. A final
// in-place blend pass supplies whole-frame opacity and rounded-corner masking
// on platforms/compositors that cannot apply them natively.
//
// Renderer owns the SDL resources (renderer, atlas texture, theme, batch) and
// composes the painters in paint order; the painters own their layer's logic.
#pragma once

#include <memory>

#include "core/Result.h"
#include "core/Types.h"
#include "render/FontSpec.h"
#include "render/Painter.h"

struct SDL_Renderer;

namespace pt {

class Renderer {
public:
    Renderer();
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    Result<void> init(SDL_Renderer* renderer, const FontSpec& font,
                      const Theme& theme);
    void shutdown();

    Result<void> setFont(const FontSpec& font);
    void setTheme(const Theme& theme);
    // Drops the frame batch storage and spare painter cache capacity while
    // hidden/idle. The glyph atlas and font stay loaded for the next show.
    void releaseIdleMemory();

    int cellWidth(TextSize size = TextSize::Normal) const;
    int cellHeight(TextSize size = TextSize::Normal) const;
    // Edge length of the live glyph atlas texture (grows on demand).
    int atlasSize() const;

    // Draws one whole frame into the current render target. Paint order:
    // base fill -> background runs -> selection -> search highlights -> cell
    // glyphs -> preedit -> cursor -> search bar -> scrollbar -> marker rail ->
    // kitty/sixel images -> tab bar -> context menu -> rail hover tooltip ->
    // batch flush.
    void draw(const FrameScene& scene);

    // Drops every cached image texture for one screen. Called when a pane
    // closes or a tab is switched away so hidden images release GPU copies.
    void releaseImagesFor(const ScreenView* screen);

    // Applies items of window chrome that no platform layer handled after the
    // frame was drawn into the current target: a whole-frame opacity multiply
    // when the compositor has no window-alpha protocol (e.g. GNOME Wayland
    // lacks wp_alpha_modifier_v1), and a rounded-corner alpha mask when there
    // is no native window chrome (Linux). Coordinates are logical window
    // points. Returns false without modifying the frame when the SDL renderer
    // lacks custom blend modes (the software renderer).
    bool applyWindowEffects(int w, int h, float opacity, int cornerRadius);

    // Applies only the rounded-corner alpha mask for logical rect w x h in the
    // current render transform. The renderer-scaled animation path calls this
    // before restoring its scale/viewport, then applies the whole-frame
    // opacity after restore is complete.
    bool applyWindowCorners(int w, int h, int cornerRadius);

    // Applies only the whole-frame opacity multiply (no corner mask) for
    // logical rect w x h.
    bool applyWindowOpacity(int w, int h, float opacity);

    // Whether this renderer can run the in-app opacity/rounded-corner pass
    // above: true after a successful init() when SDL accepts the custom blend
    // mode, false before init()/after shutdown() and for the software renderer.
    // The settings panel reads this to disable opacity/corner controls that
    // cannot take effect.
    bool windowEffectsSupported() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Maps the logical coordinate space logicalW x logicalH points onto the entire
// output. On a fractional display scale the backing store rounds to whole
// pixels per axis (994x602 points -> 1243x753 pixels at 125%), so a uniform
// LETTERBOX scale truncates one axis and leaves its last physical row or column
// outside the logical area. The clear colour still paints that edge, but
// background fills, corner masks and the opacity pass do not, which shows as an
// unmasked square line on a rounded window. STRETCH uses the per-axis backing
// ratio (the same mapping the settings window gets from SDL_SetRenderScale);
// the aspect difference is only the subpixel rounding.
bool setLogicalPresentation(SDL_Renderer* renderer, int logicalW,
                            int logicalH);

}  // namespace pt
