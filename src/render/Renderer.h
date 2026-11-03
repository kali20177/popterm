// Terminal renderer: FreeType glyphs -> A8 atlas -> SDL_RenderGeometry batches.
//
// No window-sized offscreen textures: draw straight to the window and let the
// compositor handle shadow/rounded corners.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "core/Types.h"
#include "term/ScreenView.h"
#include "ui/TabBar.h"

struct SDL_Renderer;

namespace pt {

struct FontSpec {
    std::string path;      // empty -> platform default monospace
    int px = 14;           // logical pixels (window points)
    float lineHeight = 1.0f;
    int atlasSize = 1024;
    // Device pixels per logical pixel. Glyphs are rasterised at px *
    // rasterScale so a HiDPI output samples the atlas 1:1; layout and all
    // drawing coordinates stay in logical pixels.
    float rasterScale = 1.0f;
    // Fonts consulted when the primary face has no glyph (CJK, symbols,
    // emoji). Empty -> platform defaults.
    std::vector<std::string> fallbackPaths;
};

class Renderer {
public:
    Renderer();
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool init(SDL_Renderer* renderer, const FontSpec& font, const Theme& theme,
              std::string* err);
    void shutdown();

    bool setFont(const FontSpec& font, std::string* err);
    void setTheme(const Theme& theme);

    int cellWidth() const;
    int cellHeight() const;

    // Requested pixel size for a given grid size.
    int widthForCols(int cols) const;
    int heightForRows(int rows) const;
    int colsForWidth(int px) const;
    int rowsForHeight(int px) const;

    // Draws the whole visible grid into the current render target.
    // padding is inside the window; focused controls the cursor style.
    // selection is in display coordinates and may be null; cursorVisible
    // implements the blink phase. preedit is the uncommitted IME composition
    // and menu is the inline context menu, both drawn above the grid. tabBar,
    // when non-null and taller than zero, occupies the top strip and pushes
    // the grid down by its height.
    void draw(const ScreenView& screen, int windowW, int windowH, int padding,
              bool focused, const SelRange* selection = nullptr,
              bool cursorVisible = true,
              const PreeditOverlay* preedit = nullptr,
              const MenuOverlay* menu = nullptr,
              const TabBarOverlay* tabBar = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
