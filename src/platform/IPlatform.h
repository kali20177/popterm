#pragma once

#include <functional>
#include <memory>
#include <string>

#include "core/Hotkey.h"
#include "core/Types.h"

struct SDL_Window;

namespace pt {

class IHotkey {
public:
    virtual ~IHotkey() = default;

    // Registers a system-wide hotkey. cb is invoked on the main thread (the
    // platform layer is responsible for marshalling if needed).
    virtual bool registerHotkey(const HotkeySpec& spec,
                                std::function<void()> cb,
                                std::string* err) = 0;
    virtual void unregister() = 0;
};

struct Platform {
    std::unique_ptr<IHotkey> hotkey;

    // Usable area (excludes menu bar / Dock / taskbar) of the screen under the
    // pointer, falling back to the primary screen.
    std::function<Rect()> activeScreenUsableBounds;

    // Brings the application/window to the front.
    std::function<void()> activateApp;

    // Optional per-frame pump for platform event sources (e.g. the dedicated
    // X11 connection used by the hotkey grab). Called from the main loop.
    std::function<void()> pollEvents;

    // Applies native window chrome that SDL does not expose: rounded corners
    // and a drop shadow. Linux compositors handle this themselves, so the hook
    // is null there.
    std::function<void(SDL_Window*, int cornerRadiusPx, bool shadow)>
        applyWindowChrome;

    // Audible bell (terminal BEL when [term] bell = "audible").
    std::function<void()> beep;
};

std::unique_ptr<Platform> createPlatform();

}  // namespace pt
