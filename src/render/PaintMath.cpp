// Painting arithmetic with no SDL dependency: label fitting, menu-row clipping,
// animation rectangles and corner-mask coverage. Shared by the painters,
// Renderer, App and headless tests.
#include "render/PaintMath.h"

#include <algorithm>
#include <cmath>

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

uint64_t clusterKey(std::span<const uint32_t> cps, uint32_t style, int spanPx,
                    uint32_t variant) {
    // FNV-1a over the codepoints, then the style, span and size variant. 64
    // bits is far more than a per-frame cache needs; a collision could only
    // ever draw a different cluster, never corrupt state.
    uint64_t hash = 14695981039346656037ull;
    const auto mix = [&hash](uint64_t value) {
        hash ^= value;
        hash *= 1099511628211ull;
    };
    mix(cps.size());
    for (uint32_t cp : cps) mix(cp);
    mix(style & 3u);
    mix(static_cast<uint32_t>(spanPx));
    mix(variant);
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

int effectiveCornerRadius(int windowW, int windowH, int radiusPx) {
    if (windowW <= 0 || windowH <= 0 || radiusPx <= 0) return 0;
    return std::min(radiusPx, std::min(windowW, windowH) / 2);
}

uint8_t cornerMaskCoverage(int corner, int size, int x, int y) {
    if (corner < 0 || corner > 3 || size <= 0 || x < 0 || x >= size || y < 0 ||
        y >= size) {
        return 0;
    }

    // The quarter-circle is centered on the inner corner of the tile. Mirror
    // the pixel into the top-left tile and sample four subpixels per axis so
    // the curved edge gets fractional alpha instead of a hard staircase.
    const int px = corner == 1 || corner == 3 ? size - 1 - x : x;
    const int py = corner == 2 || corner == 3 ? size - 1 - y : y;
    const double radius = static_cast<double>(size);
    const double centerX = radius;
    const double centerY = radius;
    constexpr int kSamples = 4;
    int covered = 0;
    for (int sy = 0; sy < kSamples; ++sy) {
        for (int sx = 0; sx < kSamples; ++sx) {
            const double sxPos =
                static_cast<double>(px) + (sx + 0.5) / kSamples;
            const double syPos =
                static_cast<double>(py) + (sy + 0.5) / kSamples;
            const double dx = centerX - sxPos;
            const double dy = centerY - syPos;
            if (dx * dx + dy * dy <= radius * radius) ++covered;
        }
    }
    constexpr int kTotal = kSamples * kSamples;
    return static_cast<uint8_t>((covered * 255 + kTotal / 2) / kTotal);
}

Rect intersectRect(const Rect& a, const Rect& b) {
    const int x0 = std::max(a.x, b.x);
    const int y0 = std::max(a.y, b.y);
    const int x1 = std::min(a.x + std::max(0, a.w), b.x + std::max(0, b.w));
    const int y1 = std::min(a.y + std::max(0, a.h), b.y + std::max(0, b.h));
    if (x1 <= x0 || y1 <= y0) return Rect{x0, y0, 0, 0};
    return Rect{x0, y0, x1 - x0, y1 - y0};
}

Rect slideViewportRect(float slideX, float slideY, int logicalW,
                       int logicalH) {
    const int w = std::max(0, logicalW);
    const int h = std::max(0, logicalH);
    return Rect{static_cast<int>(std::lround(slideX * static_cast<float>(w))),
                static_cast<int>(std::lround(slideY * static_cast<float>(h))),
                w, h};
}

Rect centeredScaleViewportRect(float scaleX, float scaleY, int logicalW,
                               int logicalH) {
    const int w = std::max(0, logicalW);
    const int h = std::max(0, logicalH);
    if (w == 0 || h == 0 || !(scaleX > 0.0f) || !(scaleY > 0.0f)) {
        return Rect{0, 0, 0, 0};
    }
    const auto inset = [](int extent, float scale) {
        return static_cast<int>(std::lround(
            static_cast<float>(extent) * (1.0f - scale) / (2.0f * scale)));
    };
    return Rect{inset(w, scaleX), inset(h, scaleY), w, h};
}

WindowOpacityPlan windowOpacityPlan(bool nativeWindowAlpha,
                                    float configuredOpacity) {
    WindowOpacityPlan plan;
    if (nativeWindowAlpha) return plan;
    plan.rendererPass = true;
    plan.opacity = std::clamp(configuredOpacity, 0.0f, 1.0f);
    return plan;
}

bool sceneContentVisible(float opacity, float reveal, float slideX,
                         float slideY, float contentCover, float crtCover) {
    if (!(opacity > 0.0f)) return false;
    if (!(reveal > 0.0f)) return false;
    if (std::fabs(slideX) >= 1.0f || std::fabs(slideY) >= 1.0f) return false;
    if (contentCover >= 1.0f) return false;
    if (crtCover >= 1.0f) return false;
    return true;
}

}  // namespace pt
