// Platform/renderer capabilities used by the settings panel to disable or
// annotate rows that cannot take effect. App translates IPlatform and
// Renderer capabilities into this struct so popterm_ui stays free of platform
// and renderer headers.
#pragma once

#include <string>

namespace pt {

struct ConfigKey;

struct SettingsCapabilities {
    bool alwaysOnTop = true;           // platform can keep the popup above others
    bool nativePlacement = true;       // app may place the toplevel itself
    bool windowChrome = true;          // native window chrome (macOS shadow)
    bool windowAlpha = true;           // compositor honors per-window alpha
    bool rendererWindowEffects = true; // renderer blend pass for opacity/corners
    bool notifications = true;         // desktop notification backend present
    bool audibleBell = true;           // platform has an audible bell path
};

struct SettingsRowGate {
    bool enabled = true;
    std::string tooltipEn;
    std::string tooltipZh;
};

// Applies capability gating and appends any platform-specific explanation to
// the schema tooltip for one row. Pure: no ImGui, so both languages and every
// capability combination are testable headlessly.
SettingsRowGate settingsRowGate(const ConfigKey& key,
                                const SettingsCapabilities& caps);

}  // namespace pt
