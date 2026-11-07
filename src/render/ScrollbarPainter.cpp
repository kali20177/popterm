#include "render/ScrollbarPainter.h"

#include <algorithm>

#include "core/Types.h"
#include "render/Painter.h"

namespace pt {

ScrollbarPainter::ScrollbarPainter(const Theme& theme) : theme_(theme) {}

void ScrollbarPainter::paint(QuadBatch& batch,
                             const ScrollbarOverlay& overlay) const {
    const Rect& track = overlay.track;
    const Rect& thumb = overlay.thumb;
    if (track.w <= 0 || track.h <= 0 || thumb.w <= 0 || thumb.h <= 0) return;

    const SDL_FColor bg = toFColor(theme_.resolve(theme_.defaultBg));
    const SDL_FColor fg = toFColor(theme_.resolve(theme_.defaultFg));

    // The track is a barely visible rail: enough to find the bar, low enough
    // alpha that the last column of text stays readable underneath.
    SDL_FColor trackColor = mixColor(bg, fg, 0.16f);
    trackColor.a = (overlay.hovered || overlay.dragging) ? 0.22f : 0.12f;
    batch.addSolidQuad(static_cast<float>(track.x), static_cast<float>(track.y),
                       static_cast<float>(track.x + track.w),
                       static_cast<float>(track.y + track.h), trackColor);

    // The thumb mixes the selection colour toward the foreground and is inset
    // 2 px horizontally so the rail reads as a groove. A very narrow bar
    // reduces the inset instead of dropping the thumb entirely.
    SDL_FColor thumbColor =
        mixColor(toFColor(theme_.resolve(theme_.selection)), fg, 0.35f);
    thumbColor.a =
        overlay.dragging ? 0.95f : (overlay.hovered ? 0.82f : 0.62f);
    const int inset = std::min(2, (thumb.w - 1) / 2);
    const int left = thumb.x + inset;
    const int right = thumb.x + thumb.w - inset;
    if (right <= left) return;
    batch.addSolidQuad(static_cast<float>(left), static_cast<float>(thumb.y),
                       static_cast<float>(right),
                       static_cast<float>(thumb.y + thumb.h), thumbColor);
}

}  // namespace pt
