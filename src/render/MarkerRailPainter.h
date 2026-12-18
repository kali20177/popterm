// Paints the right-edge marker rail: one right-aligned 2 px mark per visible
// command in the fixed-pitch ladder.
//
// Geometry comes from MarkerRailOverlay, which App derives from
// GridGeometry::railRect + pairRailCommands + layoutMarkerRail(); the painter
// only adds the theme colours and the animated hover width from each dash's
// hoverT. Drawn above the grid, images, search panel and scrollbar (same
// chrome layer, own column), below the tab strip and the context menu.
#pragma once

#include "core/Rail.h"
#include "render/Painter.h"

namespace pt {

class MarkerRailPainter {
public:
    explicit MarkerRailPainter(const Theme& theme);

    void paint(QuadBatch& batch, const MarkerRailOverlay& overlay) const;

private:
    const Theme& theme_;
};

// The colour of one dash: the three-state base (failure red / finished
// foreground / running faint) with the hover alpha raise scaled by hoverT in
// [0, 1]. Paint() renders exactly this; exposed so the headless structural
// test pins the hover rule without pixel assertions.
SDL_FColor railDashColor(const Theme& theme, const RailDash& dash,
                         float hoverT);

}  // namespace pt
