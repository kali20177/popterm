// Tab-strip layers, transcribed from the monolithic renderer without changing
// a single coordinate, colour or alpha.
#include "render/TabBarPainter.h"

#include <algorithm>
#include <cmath>

#include "render/TextPainter.h"

namespace pt {

TabBarPainter::TabBarPainter(TextPainter& text, const Theme& theme)
    : text_(text), theme_(theme) {}

void TabBarPainter::paint(QuadBatch& batch, const TabBarOverlay& bar,
                          int windowW) const {
    const int cellW = text_.cellWidth();
    const int cellH = text_.cellHeight();
    const float ascent = text_.ascent();

    const SDL_FColor bg = toFColor(theme_.resolve(theme_.defaultBg));
    const SDL_FColor fg = toFColor(theme_.resolve(theme_.defaultFg));
    const SDL_FColor barBg = mixColor(bg, fg, 0.07f);
    const SDL_FColor border = mixColor(bg, fg, 0.20f);
    const SDL_FColor hoverBg = mixColor(bg, fg, 0.13f);
    const SDL_FColor dimText = mixColor(bg, fg, 0.42f);
    const SDL_FColor iconColor = mixColor(bg, fg, 0.72f);
    SDL_FColor accent = toFColor(theme_.resolve(theme_.cursor));
    accent = mixColor(accent, fg, 0.20f);

    const float fullW = static_cast<float>(windowW);
    const float barH = static_cast<float>(bar.height);
    batch.addSolidQuad(0.0f, 0.0f, fullW, barH, barBg);
    batch.addSolidQuad(0.0f, barH - 1.0f, fullW, barH, border);

    // The strip viewport: tabs scrolled past either edge are clipped here, so
    // a partially visible tab can never paint over the fixed gear/plus.
    const int viewLeft = std::max(0, bar.viewLeft);
    const int viewRight = std::max(viewLeft, bar.viewRight);
    const float clipLeft = static_cast<float>(viewLeft);

    for (const TabBarItem& item : bar.items) {
        if (item.rect.w <= 0 || item.rect.h <= 0) continue;
        const int clippedX0 = std::max(item.rect.x, viewLeft);
        const int clippedX1 = std::min(item.rect.x + item.rect.w, viewRight);
        if (clippedX1 <= clippedX0) continue;
        const float x0 = static_cast<float>(clippedX0);
        const float y0 = static_cast<float>(item.rect.y);
        const float x1 = static_cast<float>(clippedX1);
        const float y1 = static_cast<float>(item.rect.y + item.rect.h);

        if (item.active) {
            batch.addSolidQuad(x0, y0, x1, y1, bg);
            batch.addSolidQuad(x0, y1 - 2.0f, x1, y1, accent);
        } else if (item.hovered) {
            batch.addSolidQuad(x0, y0, x1, y1, hoverBg);
        }

        const float baseline =
            y0 + (static_cast<float>(item.rect.h) - static_cast<float>(cellH)) *
                     0.5f +
            ascent;
        const SDL_FColor textColor =
            item.active ? fg
                        : (item.hovered ? mixColor(bg, fg, 0.88f) : dimText);

        // The layout owns the close reserve: the label area ends before the
        // cross, so an ellipsis can never paint over it. The right limit and
        // the left clip follow the scroll viewport, so a label crossing the
        // edge elides at the edge instead of running under the gear.
        const float textX0 = static_cast<float>(item.textRect.x);
        const float textX1 = static_cast<float>(
            std::min(item.textRect.x + item.textRect.w, viewRight));
        if (textX1 > textX0) {
            text_.drawText(batch, item.title, textX0, baseline, textX1,
                           textColor, TextSize::Normal, clipLeft);
        }

        if (item.showClose) {
            const float cx0 = static_cast<float>(item.closeRect.x);
            const float cy0 = static_cast<float>(item.closeRect.y);
            const float cx1 = cx0 + static_cast<float>(item.closeRect.w);
            const float cy1 = cy0 + static_cast<float>(item.closeRect.h);
            if (item.closeHovered) {
                batch.addSolidQuad(cx0, cy0, cx1, cy1, mixColor(bg, fg, 0.24f));
            }
            const SDL_FColor cross =
                item.closeHovered ? fg : mixColor(bg, fg, 0.60f);
            const float ccx = (cx0 + cx1) * 0.5f;
            const float left = ccx - static_cast<float>(cellW) * 0.5f;
            text_.drawText(batch, "\xC3\x97", left, baseline,
                           left + static_cast<float>(cellW) * 2.0f, cross);
        }
    }

    if (bar.plusRect.w > 0 && bar.plusRect.h > 0) {
        const float x0 = static_cast<float>(bar.plusRect.x);
        const float y0 = static_cast<float>(bar.plusRect.y);
        const float x1 = x0 + static_cast<float>(bar.plusRect.w);
        const float y1 = y0 + static_cast<float>(bar.plusRect.h);
        if (bar.plusHovered) batch.addSolidQuad(x0, y0, x1, y1, hoverBg);
        const float cx = (x0 + x1) * 0.5f;
        const float cy = (y0 + y1) * 0.5f;
        const float arm = static_cast<float>(bar.plusRect.w) * 0.26f;
        const SDL_FColor c = bar.plusHovered ? fg : iconColor;
        batch.addSolidQuad(cx - arm, cy - 1.0f, cx + arm, cy + 1.0f, c);
        batch.addSolidQuad(cx - 1.0f, cy - arm, cx + 1.0f, cy + arm, c);
    }

    if (bar.gearRect.w > 0 && bar.gearRect.h > 0) {
        const float x0 = static_cast<float>(bar.gearRect.x);
        const float y0 = static_cast<float>(bar.gearRect.y);
        const float x1 = x0 + static_cast<float>(bar.gearRect.w);
        const float y1 = y0 + static_cast<float>(bar.gearRect.h);
        if (bar.gearHovered) batch.addSolidQuad(x0, y0, x1, y1, hoverBg);
        drawGear(batch, bar.gearRect, bar.gearHovered ? fg : iconColor,
                 bar.gearHovered ? hoverBg : barBg);
    }
}

void TabBarPainter::drawGear(QuadBatch& batch, const Rect& r,
                             const SDL_FColor& color,
                             const SDL_FColor& holeColor) const {
    const float cx = static_cast<float>(r.x) + static_cast<float>(r.w) * 0.5f;
    const float cy = static_cast<float>(r.y) + static_cast<float>(r.h) * 0.5f;
    const float outer = static_cast<float>(std::min(r.w, r.h)) * 0.5f - 1.0f;
    const float root = outer * 0.62f;
    const float hole = outer * 0.32f;
    // Below ~8px radius eight teeth merge into a blob; six read better.
    const int kTeeth = outer < 8.0f ? 6 : 8;

    batch.addDisc(cx, cy, root, 24, color);
    for (int i = 0; i < kTeeth; ++i) {
        const float a =
            6.2831853f * static_cast<float>(i) / static_cast<float>(kTeeth);
        const float halfRoot = 0.30f;
        const float halfTip = 0.17f;
        const float xs[4] = {cx + std::cos(a - halfRoot) * root,
                             cx + std::cos(a - halfTip) * outer,
                             cx + std::cos(a + halfTip) * outer,
                             cx + std::cos(a + halfRoot) * root};
        const float ys[4] = {cy + std::sin(a - halfRoot) * root,
                             cy + std::sin(a - halfTip) * outer,
                             cy + std::sin(a + halfTip) * outer,
                             cy + std::sin(a + halfRoot) * root};
        batch.addPoly4(xs, ys, color);
    }
    batch.addDisc(cx, cy, hole, 20, holeColor);
}

}  // namespace pt
