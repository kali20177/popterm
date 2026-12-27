#include "render/RailTooltipPainter.h"

#include <algorithm>

#include "render/TextPainter.h"

namespace pt {

RailTooltipPainter::RailTooltipPainter(TextPainter& text, const Theme& theme)
    : text_(text), theme_(theme) {}

void RailTooltipPainter::paint(QuadBatch& batch,
                               const RailTooltip& tooltip) const {
    if (!tooltip.visible()) return;

    const bool hasOutput = tooltip.outputEnd > tooltip.outputBegin;
    const int normalH = std::max(1, text_.cellHeight());
    const int smallH =
        hasOutput ? std::max(1, text_.cellHeight(TextSize::Small)) : normalH;
    const float normalAscent = text_.ascent();
    const float smallAscent =
        hasOutput ? text_.ascent(TextSize::Small) : normalAscent;

    const SDL_FColor bg = toFColor(theme_.resolve(theme_.defaultBg));
    const SDL_FColor fg = toFColor(theme_.resolve(theme_.defaultFg));
    const SDL_FColor panel = mixColor(bg, fg, 0.10f);
    const SDL_FColor border = mixColor(bg, fg, 0.30f);
    // The status line (when the tooltip carries one; a still-running command
    // has none) reads dimmer than the command text, in the search bar's dim
    // vocabulary; a failure takes the dash's ANSI red so the tooltip and the
    // rail agree on the state's colour. The output snippet sits between the
    // two: same dim vocabulary as the status, so the command line stays the
    // strongest line in the card.
    const SDL_FColor dim = mixColor(bg, fg, 0.48f);
    SDL_FColor status = dim;
    if (tooltip.statusDone && tooltip.statusExit != 0) {
        status = toFColor(theme_.resolve(Color::palette(1)));
        status.a = 0.90f;
    }

    const float x0 = static_cast<float>(tooltip.rect.x);
    const float y0 = static_cast<float>(tooltip.rect.y);
    const float x1 = x0 + static_cast<float>(tooltip.rect.w);
    const float y1 = y0 + static_cast<float>(tooltip.rect.h);
    const float left = x0 + static_cast<float>(kRailTooltipPaddingPx);
    const float right = x1 - static_cast<float>(kRailTooltipPaddingPx);

    batch.addPanel(x0, y0, x1, y1, panel, border);

    const int lines = static_cast<int>(tooltip.lines.size());
    float top = y0 + static_cast<float>(kRailTooltipPaddingPx);
    for (int i = 0; i < lines; ++i) {
        const bool isStatus = i == tooltip.statusIndex;
        const bool isOutput = railTooltipLineIsOutput(tooltip, i);
        const int cellH = isOutput ? smallH : normalH;
        const float cellAscent = isOutput ? smallAscent : normalAscent;
        const float lineH =
            static_cast<float>(cellH + kRailTooltipLineGapPx);
        if (isStatus && i > 0) {
            // The divider rides the gap above the status line, keeping the
            // command text and its state visually apart. No statusIndex, no
            // divider: the whole panel is command/output text.
            batch.addSolidQuad(left, top - kRailTooltipLineGapPx / 2.0f, right,
                               top - kRailTooltipLineGapPx / 2.0f + 1.0f,
                               dim);
        }
        const float baseline =
            top + (lineH - static_cast<float>(cellH)) * 0.5f + cellAscent;
        text_.drawText(batch, tooltip.lines[static_cast<size_t>(i)], left,
                       baseline, right,
                       isStatus ? status : (isOutput ? dim : fg),
                       isOutput ? TextSize::Small : TextSize::Normal);
        top += lineH;
    }
}

}  // namespace pt
