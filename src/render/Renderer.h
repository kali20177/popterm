// Terminal renderer: FreeType glyphs -> A8 atlas -> SDL_RenderGeometry batches.
//
// No window-sized offscreen textures: draw straight to the window and let the
// compositor handle shadow/rounded corners.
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

    int cellWidth() const;
    int cellHeight() const;

    // Draws one whole frame into the current render target. Paint order:
    // base fill -> background runs -> selection -> search highlights -> cell
    // glyphs -> preedit -> cursor -> search bar -> scrollbar -> marker rail ->
    // kitty/sixel images -> tab bar -> context menu -> rail hover tooltip ->
    // batch flush.
    void draw(const FrameScene& scene);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
