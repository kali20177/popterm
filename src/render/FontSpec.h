// Font selection shared by the config, the renderer and the glyph provider.
//
// It lives in its own header so config and font code do not have to include
// the whole Renderer just to name a font.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace pt {

// Text size variants served by one TextPainter and glyph atlas. The small
// variant is rasterised from the same faces at a reduced pixel size, so it
// stays hinted and crisp instead of being a scaled bitmap of the normal size.
enum class TextSize : uint8_t { Normal, Small };

// The small variant's pixel size for a configured base size. A plain ratio
// keeps it proportional across font zoom and config sizes; tiny sizes clamp
// to the base so the variant never becomes unreadable or larger than normal.
inline constexpr double kSmallTextScale = 0.85;
constexpr int smallTextPx(int basePx) {
    if (basePx <= 0) return 0;
    const int px = static_cast<int>(
        static_cast<double>(basePx) * kSmallTextScale + 0.5);
    return px < 1 ? 1 : (px > basePx ? basePx : px);
}

struct FontSpec {
    std::string path;      // empty -> platform default monospace
    int px = 14;           // logical pixels (window points)
    float lineHeight = 1.0f;
    // Edge length of the initial glyph atlas texture. The renderer grows it
    // geometrically up to maxAtlasSize when the visible glyph working set no
    // longer fits, so common sessions do not reserve a large texture up front.
    int atlasSize = 256;
    int maxAtlasSize = 2048;
    // Device pixels per logical pixel. Glyphs are rasterised at px *
    // rasterScale so a HiDPI output samples the atlas 1:1; layout and all
    // drawing coordinates stay in logical pixels.
    float rasterScale = 1.0f;
    // Fonts consulted when the primary face has no glyph (CJK, symbols,
    // emoji). Empty -> platform defaults.
    std::vector<std::string> fallbackPaths;
    // Resolved UI language ("zh"/"en"; empty -> the system language) used to
    // pick the one CJK collection face opened at startup and to order the
    // remaining faces. Not a config key.
    std::string language;
};

// Settings-panel font. Path empty -> platform UI sans; px is the body text
// size, and the smaller/title/mono sizes derive from it.
struct UiFontSpec {
    std::string path;
    int px = 17;
};

// Font zoom is a session-local override of FontSpec::px: it is never written
// back to the config. The bounds keep a step from producing an unreadable or
// unusably huge grid, and a step is one logical pixel.
inline constexpr int kFontZoomMinPx = 6;
inline constexpr int kFontZoomMaxPx = 72;
inline constexpr int kFontZoomStepPx = 1;

// One zoom step from the size currently in effect. A configured size outside
// [min, max] snaps to the nearest bound on the first step, whichever direction
// that step takes, instead of jumping past the range. At a bound a step
// outward returns the same size; the caller treats that as "key ignored".
constexpr int nextFontZoomPx(int currentPx, int deltaPx) {
    if (currentPx < kFontZoomMinPx) return kFontZoomMinPx;
    if (currentPx > kFontZoomMaxPx) return kFontZoomMaxPx;
    return std::clamp(currentPx + deltaPx, kFontZoomMinPx, kFontZoomMaxPx);
}

}  // namespace pt
