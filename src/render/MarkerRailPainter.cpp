#include "render/MarkerRailPainter.h"

#include <algorithm>

#include "core/Types.h"
#include "render/Painter.h"

namespace pt {

MarkerRailPainter::MarkerRailPainter(const Theme& theme) : theme_(theme) {}

SDL_FColor railDashColor(const Theme& theme, const RailDash& dash,
                         bool hovered) {
    const SDL_FColor fg = toFColor(theme.resolve(theme.defaultFg));
    SDL_FColor color = fg;
    float alpha = 0.62f;
    if (dash.done && dash.exitCode != 0) {
        color = toFColor(theme.resolve(Color::palette(1)));
        alpha = 0.82f;
    } else if (!dash.done) {
        alpha = 0.35f;
    }
    // The command at/above the viewport top is the "you are here" dash: near
    // solid, the way the reference harnesses mark the current position.
    if (dash.current) alpha = std::max(alpha, 0.95f);
    // Hover brightens without inventing a colour: the same raise the
    // scrollbar thumb gets, clamped so even a failure never overflows.
    if (hovered) alpha = std::min(1.0f, alpha + 0.20f);
    color.a = alpha;
    return color;
}

void MarkerRailPainter::paint(QuadBatch& batch,
                              const MarkerRailOverlay& overlay) const {
    if (!overlay.visible()) return;

    // No track of its own: the rail is a separate column left of the
    // scrollbar, and the ladder frame stays transparent. Each row's mark is
    // right-aligned; its width encodes the state the way the reference turns
    // do (idle 60%, hover 90%, active/failed 100%).
    for (std::size_t i = 0; i < overlay.dashes.size(); ++i) {
        const RailDash& dash = overlay.dashes[i];
        const bool hovered = static_cast<int>(i) == overlay.hoveredDash;
        const bool failed = dash.done && dash.exitCode != 0;
        const SDL_FColor color = railDashColor(theme_, dash, hovered);

        int width = kRailMarkIdleWidthPx;
        if (failed || dash.current) {
            width = kRailMarkWidthPx;
        } else if (hovered) {
            width = kRailMarkHoverWidthPx;
        }
        width = std::min(width, dash.rect.w);
        const int right = dash.rect.x + dash.rect.w;
        const int top =
            dash.rect.y + (dash.rect.h - kRailDashHeightPx) / 2;
        batch.addSolidQuad(static_cast<float>(right - width),
                           static_cast<float>(top),
                           static_cast<float>(right),
                           static_cast<float>(top + kRailDashHeightPx),
                           color);
    }
}

}  // namespace pt
