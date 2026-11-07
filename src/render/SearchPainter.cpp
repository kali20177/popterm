// Search bar layers, matching the menu's panel/shadow/border vocabulary.
#include "render/SearchPainter.h"

#include <algorithm>
#include <string>

#include "core/TabBarLayout.h"
#include "render/PaintMath.h"
#include "render/TextPainter.h"

namespace pt {

SearchPainter::SearchPainter(TextPainter& text, const Theme& theme)
    : text_(text), theme_(theme) {}

void SearchPainter::paint(QuadBatch& batch,
                          const SearchOverlay& overlay) const {
    const Rect& r = overlay.rect;
    if (r.w <= 0 || r.h <= 0) return;

    const int cellW = std::max(1, text_.cellWidth());
    const int cellH = std::max(1, text_.cellHeight());
    const float ascent = text_.ascent();

    const SDL_FColor bg = toFColor(theme_.resolve(theme_.defaultBg));
    const SDL_FColor fg = toFColor(theme_.resolve(theme_.defaultFg));
    SDL_FColor accent = toFColor(theme_.resolve(theme_.cursor));
    accent = mixColor(accent, fg, 0.20f);
    const SDL_FColor panel = mixColor(bg, fg, 0.10f);
    const SDL_FColor border =
        overlay.focused ? accent : mixColor(bg, fg, 0.30f);
    const SDL_FColor dim = mixColor(bg, fg, 0.48f);

    const float x0 = static_cast<float>(r.x);
    const float y0 = static_cast<float>(r.y);
    const float x1 = x0 + static_cast<float>(r.w);
    const float y1 = y0 + static_cast<float>(r.h);

    batch.addPanel(x0, y0, x1, y1, panel, border);

    const std::string counter =
        overlay.total > 0
            ? std::to_string(overlay.current + 1) + "/" +
                  std::to_string(overlay.total)
            : "0/0";
    const float padding = 8.0f;
    const float counterW =
        static_cast<float>(tabTextWidth(counter, cellW));
    const float counterX = std::max(x0 + padding, x1 - padding - counterW);
    const float baseline =
        y0 + (static_cast<float>(r.h) - static_cast<float>(cellH)) * 0.5f +
        ascent;

    // The query elides with an ellipsis at the counter, so a long query can
    // never paint over the match count.
    const bool empty = overlay.query.empty();
    const std::string& text = empty ? overlay.hint : overlay.query;
    text_.drawText(batch, text, x0 + padding, baseline,
                   std::max(x0 + padding, counterX - padding),
                   empty ? dim : fg);
    text_.drawText(batch, counter, counterX, baseline, x1 - padding, dim);
}

}  // namespace pt
