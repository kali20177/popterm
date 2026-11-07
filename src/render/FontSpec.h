// Font selection shared by the config, the renderer and the glyph provider.
//
// It lives in its own header so config and font code do not have to include
// the whole Renderer just to name a font.
#pragma once

#include <string>
#include <vector>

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

}  // namespace pt
