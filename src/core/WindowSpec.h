// Geometry/animation description of the popup window.
//
// It lives in core/ so Config can name a WindowSpec without including the SDL
// adapter (app/WindowController.h) and PresentationController can include it
// without owning the type. Both are pure value types with no SDL dependency.
#pragma once

#include "core/Transition.h"
#include "core/Types.h"

namespace pt {

struct WindowSpec {
    // A centred, normal-aspect window is a better first-run default than a
    // wide drop-down strip that the settings window would dwarf.
    PlacementMode placement = PlacementMode::Center;
    int widthPx = 1000;
    int heightPx = 620;
    int marginPx = 10;        // distance from the screen edge for drop-down
    int screenPaddingPx = 16; // keep some breathing room from screen edges
    // Normal stacking by default: the popup still comes to the front when it
    // is summoned, but clicking another app leaves it behind (and visible
    // unless hide_on_focus_loss is set). Opt back into quake-style pinning.
    bool alwaysOnTop = false;
    float opacity = 1.0f;
    int cornerRadiusPx = 0;   // macOS layer or Linux renderer mask; 0 = square
    bool shadow = false;      // macOS only
    AnimationSpec animation{};
};

}  // namespace pt
