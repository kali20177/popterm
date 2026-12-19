// Pure policy for terminal alerts (BEL and OSC 9/777 notifications) plus the
// in-app attention reminder. The clock and drawing live in App/Renderer, so
// these focus and fallback rules can be tested without SDL.
#pragma once

#include <string_view>

#include "app/Config.h"

namespace pt {

// Either popterm window (the popup terminal or its settings panel) holding
// focus counts as the application having focus. Moving focus between the two
// windows must not look like the application losing focus.
inline bool appHasFocus(bool terminalFocused, bool settingsOpen,
                        bool settingsFocused) {
    return terminalFocused || (settingsOpen && settingsFocused);
}

enum class BellAction {
    None,
    Beep,         // ask the platform for an audible bell
    VisualAlert,  // show the in-app attention border
};

// Decides what one BEL burst should do. Visual bells only alert when the app
// is unfocused; audible asks for a beep when a path exists and otherwise
// falls back to the visible alert.
inline BellAction bellAction(BellMode mode, bool appFocused,
                             bool audibleBell) {
    switch (mode) {
        case BellMode::Off:
            return BellAction::None;
        case BellMode::Audible:
            return audibleBell ? BellAction::Beep : BellAction::VisualAlert;
        case BellMode::Visual:
        default:
            return appFocused ? BellAction::None : BellAction::VisualAlert;
    }
}

// Notifications stay silent while the app has focus and when the switch is
// off (off means no alerts at all, not "fall back to a flash"). Failures after
// this check fall back to the visible alert.
inline bool shouldAlertForNotification(bool notificationsEnabled,
                                       bool appFocused) {
    return notificationsEnabled && !appFocused;
}

// One actionable line logged once when [term] bell = "audible" has no
// working platform path, or when a runtime beep fails.
inline std::string_view audibleBellFallbackMessage() {
    return "bell: audible bell is unavailable on this platform; using the "
           "in-app attention border for BELs instead. Set [term] bell = "
           "\"visual\" to silence this warning, or on Linux run under "
           "X11/XWayland (POPTERM_XWAYLAND=1) for XBell";
}

}  // namespace pt
