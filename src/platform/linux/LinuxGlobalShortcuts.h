#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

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

// Bounded automatic retry policy for asynchronous portal failures (errors,
// user cancellation, or a dropped session bus connection). One registration
// cycle makes the initial attempt plus five retries; the delays between
// attempts are bounded and capped at 30 seconds. Manual reload/re-register
// resets the cycle.
inline constexpr int kPortalMaxAttempts = 6;
int64_t portalRetryDelayMs(int retryIndex);

// Observable snapshot of the portal registration state. `attemptsMade` counts
// the CreateSession attempts started in the current registration cycle and
// `maxAttempts` is the cycle's bound (0 while idle).
struct PortalHotkeyStatus {
    HotkeyState state = HotkeyState::Idle;
    int attemptsMade = 0;
    int maxAttempts = 0;
};

// Wayland global hotkeys through org.freedesktop.portal.GlobalShortcuts.
//
// Registration is asynchronous: registerHotkey() sends CreateSession and
// returns true after the request is queued; poll() (called from
// IPlatform::pollEvents) drives CreateSession -> BindShortcuts -> Activated.
// The compositor may show a one-time consent dialog, so the callback can start
// firing only after BindShortcuts has been confirmed.
//
// Asynchronous failures (a portal error, a cancelled confirmation dialog, or
// a session bus disconnect) do not stay dead: poll() schedules a bounded
// automatic retry with backoff and keeps the callback/spec alive for it. The
// state is observable through state()/status() and logged; after the bounded
// retries are exhausted the backend reports Failed until registerHotkey() is
// called again (a config reload or `popterm --reload`).
class LinuxPortalHotkey final : public IHotkey {
public:
    // `clockMs` is a monotonic millisecond clock; tests inject a controllable
    // one for the retry timer. Empty uses std::chrono::steady_clock.
    explicit LinuxPortalHotkey(std::function<int64_t()> clockMs = {});
    ~LinuxPortalHotkey() override;

    LinuxPortalHotkey(const LinuxPortalHotkey&) = delete;
    LinuxPortalHotkey& operator=(const LinuxPortalHotkey&) = delete;

    // Starts a portal session. Synchronous failures (missing session bus,
    // unsupported key, send error) fill *err and return false; portal errors,
    // user cancellation and bus disconnects arrive asynchronously and are
    // retried by poll() with bounded backoff.
    bool registerHotkey(const HotkeySpec& spec,
                        std::function<void(std::string_view)> cb,
                        std::string* err) override;
    void unregister() override;
    bool isRegistered() const override;
    HotkeyState state() const override;

    // Detailed observable status for logs and tests.
    PortalHotkeyStatus status() const;

    // Drains D-Bus messages and advances the retry timer without blocking.
    // Called from the main loop.
    void poll();

    // D-Bus connection descriptor for the event loop's wake wait, or nothing
    // when no connection is open. Readiness means poll() has messages.
    std::vector<int> eventFds() const;

    // Milliseconds until the bounded retry timer is due, or nullopt when no
    // retry is scheduled.
    std::optional<int64_t> nextTimeoutMs() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
