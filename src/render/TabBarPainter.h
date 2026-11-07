// Paints the thin tab strip above the terminal grid: tab backgrounds, labels,
// close crosses, "+" and the settings gear.
//
// Rects come from core/TabBarLayout, so drawing and hit-testing can never
// disagree. The painter only adds geometry to the shared batch.
#pragma once

#include "core/TabBarLayout.h"
#include "core/Types.h"
#include "render/Painter.h"

namespace pt {

class TextPainter;

class TabBarPainter {
public:
    TabBarPainter(TextPainter& text, const Theme& theme);

    void paint(QuadBatch& batch, const TabBarOverlay& bar, int windowW) const;

private:
    // Gear icon: a disc with eight (six when tiny) teeth and a hole.
    void drawGear(QuadBatch& batch, const Rect& r, const SDL_FColor& color,
                  const SDL_FColor& holeColor) const;

    TextPainter& text_;
    const Theme& theme_;
};

}  // namespace pt
