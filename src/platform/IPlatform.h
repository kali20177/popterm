#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/Hotkey.h"
#include "core/Types.h"
#include "platform/DisplayBounds.h"

struct SDL_Window;

namespace pt {

// Observable state of a global hotkey registration. Synchronous backends use
// Idle/Bound; the asynchronous Wayland GlobalShortcuts portal also reports
// Pending, Retrying and Failed so callers, logs and tests can see automatic
// retry progress without guessing from a single boolean.
enum class HotkeyState {
    Idle,      // no registration active (initial or unregistered)
    Pending,   // registration requested; waiting for async confirmation
    Bound,     // active and ready to fire
    Retrying,  // failed; an automatic retry is scheduled or in flight
    Failed,    // gave up (bounded retries exhausted or a non-retryable error)
};

class IHotkey {
public:
    virtual ~IHotkey() = default;

    // Registers a system-wide hotkey. cb is invoked on the main thread (the
    // platform layer is responsible for marshalling if needed). The callback
    // receives the activation token supplied by the compositor for this press
    // (Wayland GlobalShortcuts portals provide one), or an empty string when
    // the backend has none. A backend may finish registration asynchronously;
    // pollEvents() drives that work and logs the eventual outcome. Calling
    // registerHotkey() again cancels any pending retry and starts a fresh
    // registration cycle.
    virtual bool registerHotkey(const HotkeySpec& spec,
                                std::function<void(std::string_view)> cb,
                                std::string* err) = 0;
    virtual void unregister() = 0;

    // True while a registration is active. Asynchronous backends report true
    // while a session is pending confirmation or already bound, and false
    // after a failure or cancellation so callers can retry.
    virtual bool isRegistered() const { return false; }

    // Fetch the observable registration state (see HotkeyState). The default
    // maps isRegistered() to Bound/Idle; asynchronous backends override it.
    virtual HotkeyState state() const {
        return isRegistered() ? HotkeyState::Bound : HotkeyState::Idle;
    }
};

// What the tray menu can ask the application to do. The app installs these
// once the window, renderer and window controller exist; a backend invokes
// them on the main thread (from run-loop callbacks or from pollEvents()).
struct TrayActions {
    std::function<void()> toggle;        // Show/hide the popup
    std::function<void()> settings;      // Show the popup and open settings
    std::function<void()> checkUpdate;   // Open the Updates page
    std::function<void()> quit;          // Stop the resident process
};

// Tray/status-item seam (M3). The surface is deliberately small: the app sets
// a title/tooltip and the actions above, shows/hides the icon and drains
// backend events once per frame. All methods default to no-ops, so a backend
// only overrides what it can actually do.
//
// Callbacks must not outlive the App: cleanup() calls setActions({}) before
// the platform (and with it the tray) is destroyed.
class ITray {
public:
    virtual ~ITray() = default;

    // Installs (or, with empty functions, clears) the menu actions. Passing
    // an empty TrayActions makes every menu entry a no-op.
    virtual void setActions(TrayActions /*actions*/) {}
    // Text shown when the pointer rests on the tray icon.
    virtual void setTooltip(std::string_view /*text*/) {}
    // Short text label next to the tray icon (macOS menu bar).
    virtual void setTitle(std::string_view /*text*/) {}
    // Known newer version for the "Check for Updates" menu entry; empty
    // clears it back to the default label.
    virtual void setUpdateAvailable(std::string_view /*version*/) {}
    // Shows or hides the tray icon.
    virtual void setVisible(bool /*visible*/) {}
    // Drains tray events that are queued rather than delivered through the
    // platform's normal run loop (Linux D-Bus). Called once per frame.
    virtual void pollEvents() {}
    // Descriptors whose readiness means pollEvents() has queued work. The
    // main loop watches them while asleep so a tray click wakes it at once.
    virtual std::vector<int> eventFds() const { return {}; }
};

// Reports which IPlatform methods have a real implementation. Defaults are
// false so a backend can set only the flags it supports. A false flag never
// makes the corresponding method unsafe to call: every method has a no-op
// default, and the flag lets the caller skip work or log the limitation.
//
// The display-server flags (nativePlacement/layerShell/globalShortcutsPortal/
// xdgActivation) describe the gap rather than an IPlatform method: on a plain
// Wayland toplevel the app cannot position its own window or grab a global
// hotkey, so animated drop-down/slide placements degrade to whatever the
// compositor chooses. They are reported separately so the UI and logs can tell
// the user exactly which fallback is active.
struct PlatformCapabilities {
    bool hotkey = false;
    bool screenBounds = false;
    // True only when activateApp() has a real implementation (macOS). On
    // Linux the method is a no-op and focus comes from SDL_RaiseWindow/the
    // window manager, so reporting true would overclaim the capability.
    bool activateApp = false;
    bool pollEvents = false;
    bool windowChrome = false;
    bool audibleBell = false;
    bool tray = false;
    // A desktop-notification backend is compiled in. The flag says the
    // platform has an implementation, not that the user granted permission or
    // that a notification daemon is running: notify() reports the actual
    // outcome.
    bool notifications = false;

    // The app can position the window itself (macOS, X11). False on a Wayland
    // toplevel, where only the compositor decides placement.
    bool nativePlacement = false;
    // The platform can keep a window above other windows. Plain Wayland's
    // xdg-shell has no such request and SDL's no-op call is not evidence of
    // success, so this is false there; X11/XWayland/macOS report true.
    bool alwaysOnTop = false;
    // The compositor can start an interactive window move on request
    // (Wayland xdg_toplevel.move). The app still tracks the press threshold
    // and calls startWindowMove() once the drag begins.
    bool compositorMove = false;
    // wlr-layer-shell is available for overlay placement (Wayland). False
    // until a layer-shell backend exists; never true on X11/macOS.
    bool layerShell = false;
    // The org.freedesktop.portal.GlobalShortcuts backend is compiled in and
    // used for Wayland hotkeys. The flag reports the backend, not a confirmed
    // binding: the compositor may still be showing its consent dialog or may
    // lack the portal interface.
    bool globalShortcutsPortal = false;
    // Token-based wayland activation through xdg_activation_v1 is actually
    // usable: Wayland session, wayland-client compiled in, and the protocol
    // global bound from the registry. False when the protocol or build
    // dependency is missing; SDL's own SDL_RaiseWindow path may still exist,
    // but that is best-effort, not a guarantee.
    bool xdgActivation = false;
};

// Result of attempting token-based window activation.
enum class ActivationOutcome {
    Sent,         // the platform sent the token activation request itself
    NotReady,     // token path exists but the target toplevel is not ready yet
    Unavailable,  // no token path (or empty/malformed token); caller may fall
                  // back to its best-effort raise path
};

// Platform abstraction: one interface with safe no-op defaults. Callers may
// invoke every method unconditionally; capabilities() tells them which calls
// have a visible effect.
class IPlatform {
public:
    virtual ~IPlatform() = default;

    virtual PlatformCapabilities capabilities() const = 0;

    // Global hotkey backend, or nullptr when the platform has none.
    virtual IHotkey* hotkey() { return nullptr; }

    // Usable area (excludes menu bar / Dock / taskbar) of the screen under the
    // pointer, falling back to the primary screen.
    virtual Rect activeScreenUsableBounds() { return {}; }

    // Usable area of the display that holds most of `rect`. A pinned window
    // lives on its own display: clamping it into the screen under the pointer
    // would drag a popup pinned on a second monitor back to the first. A rect
    // on no display at all falls back to the pointer's display.
    virtual Rect usableBoundsForRect(const Rect& rect) {
        return displayUsableBoundsContaining(rect);
    }

    // Brings the application/window to the front.
    virtual void activateApp() {}

    // Brings `window` to the front using an optional activation token from the
    // compositor (GlobalShortcuts portal, IPC, or a cold-start environment).
    // Sent when the platform sent xdg_activation_v1.activate itself; NotReady
    // when the target Wayland toplevel does not exist yet, so the caller must
    // keep the token and retry on a later tick; Unavailable when there is no
    // token path or the token is empty/malformed, so the caller may fall back
    // to best-effort SDL_RaiseWindow/activateApp. Non-Wayland platforms return
    // Unavailable.
    virtual ActivationOutcome activateWindow(SDL_Window* /*window*/,
                                             std::string_view /*activationToken*/) {
        return ActivationOutcome::Unavailable;
    }

    // Called once after the main window exists and before it is shown.
    // Wayland uses this to watch pointer presses before the first click.
    virtual void attachWindow(SDL_Window* /*window*/) {}

    // Starts a compositor-driven interactive move for `window` using the
    // latest press on it. Returns false when the backend cannot start one
    // (non-Wayland, missing seat/serial, or a stale press); callers must cancel
    // the drag or fall back to application positioning only where the platform
    // supports it, without swallowing the click.
    virtual bool startWindowMove(SDL_Window* /*window*/) { return false; }

    // Per-frame pump for platform event sources (e.g. the dedicated X11
    // connection used by the hotkey grab). Called from the main loop.
    virtual void pollEvents() {}

    // Descriptors whose readiness means pollEvents() has work (X11 hotkey
    // connection, GlobalShortcuts portal or tray D-Bus socket). The main loop
    // includes them in its event wait so hotkey and tray events wake it
    // immediately even while hidden. Non-owning and may change when a backend
    // connects or reconnects.
    virtual std::vector<int> eventFds() const { return {}; }

    // Milliseconds until pollEvents() has time-driven work (the portal retry
    // backoff), or nullopt when nothing is scheduled. A one-shot deadline for
    // the main loop, not a polling interval.
    virtual std::optional<int64_t> nextEventTimeoutMs() const {
        return std::nullopt;
    }

    // Applies native window chrome that SDL does not expose: rounded corners
    // and a drop shadow.
    virtual void applyWindowChrome(SDL_Window* /*window*/,
                                   int /*cornerRadiusPx*/, bool /*shadow*/) {}

    // Audible bell (terminal BEL when [term] bell = "audible"). Returns true
    // when the backend actually emitted a beep; false when no usable audio
    // path exists, so the caller can warn once and show the visible fallback.
    virtual bool beep() { return false; }

    // Desktop notification for a terminal event while the window is not
    // focused. Returns true when the backend submitted it; false when the
    // platform has no implementation, permission is missing/undecided or the
    // daemon is unreachable, so the caller can fall back to flashing the
    // window. Never blocks waiting for the user to answer a permission
    // prompt; text is UTF-8 and must not be logged.
    virtual bool notify(std::string_view /*title*/, std::string_view /*body*/) {
        return false;
    }

    // Current working directory of `pid`, or an empty string when it cannot
    // be read. A new tab/pane starts in the focused shell's directory; the
    // process may already be gone, which is a normal race, not an error.
    virtual std::string processCwd(int /*pid*/) { return {}; }

    // Tray seam for M3, or nullptr until a backend implements one.
    virtual ITray* tray() { return nullptr; }
};

std::unique_ptr<IPlatform> createPlatform();

}  // namespace pt
