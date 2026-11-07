// Context-menu layers, transcribed from the monolithic renderer.
#include "render/MenuPainter.h"

#include <string>

#include "render/PaintMath.h"
#include "render/TextPainter.h"

namespace pt {
namespace {

constexpr int kMenuItemCount = 3;

}  // namespace

MenuPainter::MenuPainter(TextPainter& text, const Theme& theme)
    : text_(text), theme_(theme) {}

void MenuPainter::paint(QuadBatch& batch, const MenuOverlay& menu) const {
    if (menu.w <= 0 || menu.h <= 0 || menu.itemHeight <= 0) return;

    const float ascent = text_.ascent();
    const int cellH = text_.cellHeight();

    const SDL_FColor bg = toFColor(theme_.resolve(theme_.defaultBg));
    const SDL_FColor fg = toFColor(theme_.resolve(theme_.defaultFg));
    const SDL_FColor panel = mixColor(bg, fg, 0.08f);
    const SDL_FColor border = mixColor(bg, fg, 0.30f);
    const SDL_FColor disabled = mixColor(fg, bg, 0.55f);

    const float x0 = static_cast<float>(menu.x);
    const float y0 = static_cast<float>(menu.y);
    const float x1 = x0 + static_cast<float>(menu.w);
    const float y1 = y0 + static_cast<float>(menu.h);

    batch.addPanel(x0, y0, x1, y1, panel, border);

    const float itemLeft = x0 + 12.0f;
    const float itemRight = x1 - 12.0f;
    const std::string labels[kMenuItemCount] = {
        menu.copyLabel, menu.pasteLabel, menu.settingsLabel};

    // A clamped (very small) window may cut the panel short; never paint a row
    // outside it.
    const int rows =
        visibleMenuRows(menu.h, menu.itemHeight, kMenuPadding, kMenuItemCount);
    for (int i = 0; i < rows; ++i) {
        const bool enabled = i == 0 ? menu.copyEnabled : true;
        const float iy = y0 + static_cast<float>(kMenuPadding) +
                         static_cast<float>(i * menu.itemHeight);
        if (i == menu.hovered && enabled) {
            SDL_FColor hl = toFColor(theme_.resolve(theme_.selection));
            hl.a = 0.85f;
            batch.addSolidQuad(
                x0 + 1.0f, iy + 1.0f, x1 - 1.0f,
                iy + static_cast<float>(menu.itemHeight) - 1.0f, hl);
        }
        const float textTop =
            iy + (static_cast<float>(menu.itemHeight) -
                  static_cast<float>(cellH)) *
                     0.5f;
        text_.drawText(batch, labels[i], itemLeft, textTop + ascent, itemRight,
                       enabled ? fg : disabled);
    }
}

}  // namespace pt
