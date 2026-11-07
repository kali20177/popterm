// Painting arithmetic with no SDL dependency: label fitting and menu-row
// clipping. Shared by the painters and their headless tests.
#include "render/PaintMath.h"

#include <algorithm>

#include "core/TabBarLayout.h"

namespace pt {

LabelFit fitLabel(const std::string& utf8, int cellWidth, int maxWidth) {
    LabelFit fit;
    // One cell is the smallest useful label. Without room for it a truncated
    // label could only be an ellipsis spilling over the area the caller
    // reserved (the tab close cross, the menu padding).
    if (utf8.empty() || cellWidth <= 0 || maxWidth < cellWidth) return fit;
    fit.draw = true;

    const size_t full = tabTextFit(utf8, cellWidth, maxWidth);
    if (full >= utf8.size()) {
        fit.bytes = utf8.size();
        return fit;
    }

    // Reserve one cell for the ellipsis, then refit: dropping the ellipsis
    // cell can shrink the prefix by a wide character.
    fit.bytes = tabTextFit(utf8, cellWidth, maxWidth - cellWidth);
    fit.truncated = true;
    return fit;
}

GlyphClip clipGlyphLeft(float left, float advance, float clipLeft) {
    GlyphClip clip;
    if (advance <= 0.0f) return clip;
    if (left + advance <= clipLeft) return clip;

    clip.draw = true;
    if (left < clipLeft) {
        clip.cut = clipLeft - left;
        clip.left = clipLeft;
    } else {
        clip.left = left;
    }
    return clip;
}

uint64_t clusterKey(std::span<const uint32_t> cps, uint32_t style, int spanPx) {    // FNV-1a over the codepoints, then the style and span. 64 bits is far more
    // than a per-frame cache needs; a collision could only ever draw a
    // different cluster, never corrupt state.
    uint64_t hash = 14695981039346656037ull;
    const auto mix = [&hash](uint64_t value) {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    mix(cps.size());
    for (uint32_t cp : cps) mix(cp);
    mix(style & 3u);
    mix(static_cast<uint32_t>(spanPx));
    return hash;
}

int visibleMenuRows(int panelHeight, int itemHeight, int padding, int rowCount) {
    if (panelHeight <= 0 || itemHeight <= 0 || rowCount <= 0) return 0;

    int rows = 0;
    while (rows < rowCount) {
        // Row i spans [padding + i*itemHeight, +itemHeight) from the panel
        // top. Rows are contiguous, so once one crosses the clamped bottom
        // edge every later row is cut off as well.
        const int top = padding + rows * itemHeight;
        if (top < 0 || top + itemHeight > panelHeight) break;
        ++rows;
    }
    return rows;
}

}  // namespace pt
