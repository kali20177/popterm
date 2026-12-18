#pragma once

#include <functional>
#include <memory>
#include <string>

#include "core/Hotkey.h"
#include "core/Result.h"
#include "platform/IPlatform.h"

namespace pt {

// True when this build contains the D-Bus GlobalShortcuts portal backend,
// i.e. libdbus-1 was found at configure time.
bool linuxGlobalShortcutsCompiledIn();

// Converts a parsed hotkey to the accelerator spelling the GlobalShortcuts
// portal expects (for example "<Super>Return"). Fails for keys without a
// GTK/GDK accelerator name.
Result<std::string> portalTriggerFromHotkey(const HotkeySpec& spec);

// Wayland global hotkeys through org.freedesktop.portal.GlobalShortcuts.
//
// Registration is asynchronous: registerHotkey() sends CreateSession and
// returns true after the request is queued; poll() (called from
// IPlatform::pollEvents) drives CreateSession -> BindShortcuts -> Activated.
// The compositor may show a one-time consent dialog, so the callback can start
// firing only after BindShortcuts has been confirmed.
class LinuxPortalHotkey final : public IHotkey {
public:
    LinuxPortalHotkey();
    ~LinuxPortalHotkey() override;

    LinuxPortalHotkey(const LinuxPortalHotkey&) = delete;
    LinuxPortalHotkey& operator=(const LinuxPortalHotkey&) = delete;

    // Starts a portal session. Synchronous failures (missing session bus,
    // unsupported key, send error) fill *err and return false; portal errors
    // and user cancellation arrive asynchronously and are logged by poll().
    bool registerHotkey(const HotkeySpec& spec,
                        std::function<void(std::string_view)> cb,
                        std::string* err) override;
    void unregister() override;
    bool isRegistered() const override;

    // Drains D-Bus messages without blocking. Called from the main loop.
    void poll();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
