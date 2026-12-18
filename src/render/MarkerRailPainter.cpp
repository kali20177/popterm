#include "render/MarkerRailPainter.h"

#include <algorithm>

#include "core/Types.h"
#include "render/Painter.h"

namespace pt {

MarkerRailPainter::MarkerRailPainter(const Theme& theme) : theme_(theme) {}

SDL_FColor railDashColor(const Theme& theme, const RailDash& dash,
                         float hoverT) {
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
    // scrollbar thumb gets, scaled by the animated hover progress and
    // clamped so even a failure never overflows.
    const float hover = std::clamp(hoverT, 0.0f, 1.0f);
    if (hover > 0.0f) alpha = std::min(1.0f, alpha + 0.20f * hover);
    color.a = alpha;
    return color;
}

void MarkerRailPainter::paint(QuadBatch& batch,
                              const MarkerRailOverlay& overlay) const {
    if (!overlay.visible()) return;

    // No track of its own: the rail is a separate column left of the
    // scrollbar, and the ladder frame stays transparent. Every row's mark is
    // right-aligned at the same resting width; App eases hoverT on the
    // hovered row so only that mark grows smoothly into the lane.
    for (const RailDash& dash : overlay.dashes) {
        const float hover = std::clamp(dash.hoverT, 0.0f, 1.0f);
        const SDL_FColor color = railDashColor(theme_, dash, hover);
        const float width =
            std::min(railDashWidth(hover), static_cast<float>(dash.rect.w));
        const float right = static_cast<float>(dash.rect.x + dash.rect.w);
        const float top =
            static_cast<float>(dash.rect.y +
                               (dash.rect.h - kRailDashHeightPx) / 2);
        batch.addSolidQuad(right - width, top, right,
                           top + static_cast<float>(kRailDashHeightPx), color);
    }
}

}  // namespace pt
