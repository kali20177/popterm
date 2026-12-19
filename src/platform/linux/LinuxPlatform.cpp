// Linux platform layer: SDL screen geometry plus a global hotkey backend.
//
// X11: a dedicated Xlib connection (independent of SDL's) owns the hotkey
// grab; the main loop drains its events through IPlatform::pollEvents. The
// whole grab lives on the main thread, so the callback is invoked from the
// thread that calls pollEvents(). The same call also drains the optional
// D-Bus tray, which exists on Wayland too.
//
// Wayland: the compositor protocol has no global hotkey mechanism usable by a
// regular toplevel and a toplevel cannot place itself. Global hotkeys use the
// org.freedesktop.portal.GlobalShortcuts backend in LinuxGlobalShortcuts.cpp
// when libdbus-1 was found at configure time; its asynchronous session is
// drained through IPlatform::pollEvents as well. Placement still degrades in
// this order:
//
//   1. wlr-layer-shell placement (deferred, not implemented here);
//   2. GlobalShortcuts portal hotkeys (implemented when dbus-1 is found);
//   3. a desktop shortcut bound to `popterm --toggle` (always works);
//   4. POPTERM_XWAYLAND=1, which sets SDL_HINT_VIDEO_DRIVER=x11,wayland
//      before SDL_Init: XWayland is preferred, but SDL still starts on the
//      Wayland driver when XWayland is unavailable. When x11 is selected the
//      normal X11 placement/hotkey path is used; under XWayland XGrabKey is
//      only reliable while an X11/XWayland window has keyboard focus.
//
// This file does not depend on D-Bus or generated Wayland protocol headers.
// The optional D-Bus backends live in LinuxTray.cpp (StatusNotifierItem tray),
// LinuxNotifications.cpp (org.freedesktop.Notifications) and
// LinuxGlobalShortcuts.cpp (GlobalShortcuts portal), and the optional Wayland
// drag helper in WaylandWindowMove.cpp, each compiled only when configure found
// its dependency.

#include "platform/IPlatform.h"
#include "platform/PlatformStartup.h"
#include "platform/PrimarySelection.h"
#include "platform/ProcessCwd.h"
#include "platform/linux/LinuxGlobalShortcuts.h"
#include "platform/linux/LinuxNotifications.h"
#include "platform/linux/LinuxTray.h"
#if defined(POPTERM_HAVE_WAYLAND)
#include "platform/linux/WaylandActivation.h"
#include "platform/linux/WaylandPrimarySelection.h"
#include "platform/linux/WaylandWindowMove.h"
#endif

#include <SDL3/SDL.h>

#if defined(__linux__)
#include <X11/Xlib.h>
#include <X11/keysym.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/Log.h"

namespace pt {
namespace {

// ---------------------------------------------------------------------------
// Shared (SDL-only) helpers
// ---------------------------------------------------------------------------

// Usable area of the display under the pointer, falling back to the primary
// display. SDL coordinates have a top-left origin on every platform.
Rect queryActiveScreenUsableBounds() {
    float mouseX = 0.0f;
    float mouseY = 0.0f;
    SDL_GetGlobalMouseState(&mouseX, &mouseY);

    SDL_Point point{static_cast<int>(mouseX), static_cast<int>(mouseY)};
    SDL_DisplayID display = SDL_GetDisplayForPoint(&point);
    if (display == 0) display = SDL_GetPrimaryDisplay();

    SDL_Rect bounds{};
    if (display == 0 || !SDL_GetDisplayUsableBounds(display, &bounds)) {
        logWarn("no usable display bounds available (SDL: {})", SDL_GetError());
        return Rect{};
    }
    return Rect{bounds.x, bounds.y, bounds.w, bounds.h};
}

void setError(std::string* err, std::string message) {
    if (err) *err = std::move(message);
}

bool fail(std::string* err, std::string message) {
    logWarn("{}", message.c_str());
    setError(err, std::move(message));
    return false;
}

#if defined(__linux__)

// ---------------------------------------------------------------------------
// X11 hotkey backend
// ---------------------------------------------------------------------------

// Wayland fallback text. Kept verbatim so the UI can show it unchanged.
// Defense in depth: createPlatform() normally runs after SDL_Init and hides
// this backend on Wayland (hotkey() returns nullptr). If a caller obtains the
// backend before SDL selects a driver, registerHotkey() still refuses instead
// of attempting an Xlib grab.
constexpr const char* kWaylandHotkeyError =
    "global hotkeys through the X11 backend are not available on Wayland; use "
    "the GlobalShortcuts portal, bind `popterm --toggle` in your desktop's "
    "keyboard shortcut settings (GNOME: Settings > Keyboard > Custom "
    "Shortcuts) or start with POPTERM_XWAYLAND=1";

// ---------------------------------------------------------------------------
// Deferred display-server backends (not compiled; see the design doc 6.1)
// ---------------------------------------------------------------------------
//
// wlr-layer-shell placement
//   TODO(wayland-layer-shell): implement when wayland-client is an optional
//   build dependency. Protocol: zwlr_layer_surface_v1
//   (wlr-layer-shell-unstable-v1). Needs wayland-client plus generated
//   protocol headers (wayland-scanner), neither of which is a build dependency
//   today. A layer surface (set_anchor/set_margin/set_size, layer=overlay,
//   keyboard_interactivity) is not an SDL window, so wiring it means either an
//   SDL backend hook or a separate wl_surface with its own renderer. Until
//   then capabilities().layerShell and capabilities().nativePlacement stay
//   false on Wayland.
//
// xdg-activation
//   WaylandActivation.cpp binds xdg_activation_v1 from SDL's display and
//   applies tokens from the portal, IPC or a cold-start environment.
//   capabilities().xdgActivation reports true only when wayland-client was
//   compiled in and the protocol global is actually bound, not merely because
//   the SDL driver is Wayland; SDL_RaiseWindow remains a best-effort fallback.
//
// tray
//   Tray (org.kde.StatusNotifierItem + com.canonical.dbusmenu) lives in
//   LinuxTray.cpp. It is compiled in only when configure found dbus-1
//   (POPTERM_HAVE_DBUS); otherwise LinuxTray.cpp is a documented no-op and
//   capabilities().tray stays false. See TODO(linux-tray) there for the
//   interfaces still missing from the minimal implementation.

// Set by the temporary error handler installed around the grab: XGrabKey
// reports BadAccess asynchronously, so XSync() is the point where we learn
// whether the combination was already taken.
bool g_x11GrabError = false;

int silentX11ErrorHandler(Display* /*display*/, XErrorEvent* /*event*/) {
    g_x11GrabError = true;
    return 0;
}

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

// X keysym name -> keysym for the names where SDL's key name and the X11
// keysym name differ (case, "BackSpace", "Return", punctuation symbols, ...).
KeySym aliasKeysym(std::string_view lowerName) {
    struct Alias {
        std::string_view name;
        KeySym keysym;
    };
    static constexpr Alias kAliases[] = {
        {"`", XK_grave},            {"grave", XK_grave},
        {"backtick", XK_grave},     {"space", XK_space},
        {"escape", XK_Escape},      {"esc", XK_Escape},
        {"return", XK_Return},      {"enter", XK_Return},
        {"tab", XK_Tab},            {"backspace", XK_BackSpace},
        {"up", XK_Up},              {"down", XK_Down},
        {"left", XK_Left},          {"right", XK_Right},
        {"home", XK_Home},          {"end", XK_End},
        {"pageup", XK_Prior},       {"pgup", XK_Prior},
        {"pagedown", XK_Next},      {"pgdn", XK_Next},
        {"insert", XK_Insert},      {"delete", XK_Delete},
        {"del", XK_Delete},         {"printscreen", XK_Print},
        {"minus", XK_minus},        {"equal", XK_equal},
        {"equals", XK_equal},       {"plus", XK_plus},
        {"leftbracket", XK_bracketleft},
        {"rightbracket", XK_bracketright},
        {"backslash", XK_backslash}, {"semicolon", XK_semicolon},
        {"apostrophe", XK_apostrophe}, {"quote", XK_apostrophe},
        {"comma", XK_comma},        {"period", XK_period},
        {"dot", XK_period},         {"slash", XK_slash},
        {"f1", XK_F1},              {"f2", XK_F2},
        {"f3", XK_F3},              {"f4", XK_F4},
        {"f5", XK_F5},              {"f6", XK_F6},
        {"f7", XK_F7},              {"f8", XK_F8},
        {"f9", XK_F9},              {"f10", XK_F10},
        {"f11", XK_F11},            {"f12", XK_F12},
    };
    for (const Alias& alias : kAliases) {
        if (lowerName == alias.name) return alias.keysym;
    }
    return NoSymbol;
}

// Maps an SDL_Keycode to an X11 keysym. SDL publishes key names such as
// "Space", "Backspace", "`" or "Left"; most resolve through the X keysym
// name table, the rest through the alias table above.
KeySym keysymFromSdlKey(SDL_Keycode key) {
    const char* name = SDL_GetKeyName(key);
    if (!name || !*name) return NoSymbol;

    KeySym keysym = XStringToKeysym(name);
    if (keysym != NoSymbol) return keysym;

    const std::string lowerName = toLower(name);
    keysym = aliasKeysym(lowerName);
    if (keysym != NoSymbol) return keysym;

    // Printable ASCII keysyms are their code points (SDL lowercase letters
    // and X11's Latin-1 keysyms agree here).
    if (key >= 0x20 && key <= 0x7e) return static_cast<KeySym>(key);
    return NoSymbol;
}

unsigned int x11Modifiers(uint16_t mods) {
    unsigned int mask = 0;
    if (mods & kModSuper) mask |= Mod4Mask;
    if (mods & kModCtrl) mask |= ControlMask;
    if (mods & kModAlt) mask |= Mod1Mask;
    if (mods & kModShift) mask |= ShiftMask;
    return mask;
}

class X11Hotkey final : public IHotkey {
public:
    X11Hotkey() = default;
    ~X11Hotkey() override { release(); }

    bool registerHotkey(const HotkeySpec& spec,
                        std::function<void(std::string_view)> cb,
                        std::string* err) override {
        release();

        const char* driver = SDL_GetCurrentVideoDriver();
        if (driver && std::strcmp(driver, "wayland") == 0) {
            return fail(err, kWaylandHotkeyError);
        }
        if (!driver) {
            return fail(err,
                        "global hotkeys are not available: SDL video is not "
                        "initialized");
        }
        if (std::strcmp(driver, "x11") != 0) {
            std::string message =
                std::string("global hotkeys are not available on the '") +
                driver +
                "' SDL video driver; global hotkeys require X11. Bind "
                "`popterm --toggle` in your desktop's keyboard shortcut "
                "settings";
            return fail(err, std::move(message));
        }

        Display* display = XOpenDisplay(nullptr);
        if (!display) {
            return fail(err, "cannot open the X11 display ($DISPLAY); global "
                             "hotkeys are disabled");
        }

        const KeySym keysym = keysymFromSdlKey(spec.key);
        if (keysym == NoSymbol) {
            XCloseDisplay(display);
            return fail(err, "cannot translate hotkey key '" +
                                 std::string(SDL_GetKeyName(spec.key)) +
                                 "' to an X11 keysym");
        }

        const KeyCode keycode = XKeysymToKeycode(display, keysym);
        if (keycode == 0) {
            XCloseDisplay(display);
            return fail(err, "hotkey key '" +
                                 std::string(SDL_GetKeyName(spec.key)) +
                                 "' has no keycode on the current X11 keyboard "
                                 "layout");
        }

        const unsigned int baseMods = x11Modifiers(spec.mods);
        const Window root = DefaultRootWindow(display);
        // CapsLock (LockMask) and NumLock (usually Mod2Mask) must be grabbed
        // in every combination, otherwise the hotkey dies while NumLock is on.
        const unsigned int extraMods[] = {0u, LockMask, Mod2Mask,
                                          LockMask | Mod2Mask};

        // BadAccess is delivered asynchronously; suppress the default
        // handler (which would terminate the process on some setups) while
        // the grabs are issued, then flush and collect any error.
        XErrorHandler previousHandler = XSetErrorHandler(silentX11ErrorHandler);
        g_x11GrabError = false;

        std::vector<std::pair<KeyCode, unsigned int>> grabs;
        grabs.reserve(std::size(extraMods));
        for (unsigned int extra : extraMods) {
            const unsigned int mods = baseMods | extra;
            XGrabKey(display, keycode, mods, root, True, GrabModeAsync,
                     GrabModeAsync);
            grabs.emplace_back(keycode, mods);
        }
        XSelectInput(display, root, KeyPressMask);
        XSync(display, False);

        const bool grabFailed = g_x11GrabError;
        XSetErrorHandler(previousHandler);

        if (grabFailed) {
            for (const auto& grab : grabs) {
                XUngrabKey(display, grab.first, grab.second, root);
            }
            XCloseDisplay(display);
            return fail(err, "failed to grab " + hotkeyToString(spec) +
                                 ": the combination is already in use by "
                                 "another application");
        }

        display_ = display;
        root_ = root;
        grabs_ = std::move(grabs);
        callback_ = std::move(cb);
        logInfo("registered global hotkey {} (X11)",
                hotkeyToString(spec).c_str());
        return true;
    }

    void unregister() override { release(); }

    bool isRegistered() const override { return display_ != nullptr; }

    // Drains pending X11 events without blocking. Called from the main loop
    // through IPlatform::pollEvents; a no-op until a grab has been registered.
    void pump() {
        if (!display_) return;
        while (XPending(display_) > 0) {
            XEvent event;
            XNextEvent(display_, &event);
            if (event.type == KeyPress && callback_) callback_({});
        }
    }

    // X connection descriptor for the event loop's wake wait. Readiness means
    // pump() has key events to drain.
    std::vector<int> eventFds() const {
        std::vector<int> fds;
        if (display_) fds.push_back(ConnectionNumber(display_));
        return fds;
    }

private:
    void release() {
        if (display_) {
            for (const auto& grab : grabs_) {
                XUngrabKey(display_, grab.first, grab.second, root_);
            }
            grabs_.clear();
            XSync(display_, False);
            XCloseDisplay(display_);
            display_ = nullptr;
            root_ = 0;
        }
        callback_ = nullptr;
    }

    Display* display_ = nullptr;
    Window root_ = 0;
    std::vector<std::pair<KeyCode, unsigned int>> grabs_;
    std::function<void(std::string_view)> callback_;
};

// Whether a throwaway X connection can be opened for XBell. This is a startup
// probe only: beep() still opens its own connection per call, so a display
// that appears later keeps working exactly as before.
bool canOpenX11Display() {
    Display* display = XOpenDisplay(nullptr);
    if (!display) return false;
    XCloseDisplay(display);
    return true;
}

#else  // !defined(__linux__)

// Fallback used when this file is inspected/compiled outside Linux (the macOS
// build uses MacPlatform.mm instead). Keeps the translation unit parseable and
// reports the missing backend clearly if it is ever linked in.
class UnsupportedHotkey final : public IHotkey {
public:
    bool registerHotkey(const HotkeySpec& /*spec*/,
                        std::function<void(std::string_view)> /*cb*/,
                        std::string* err) override {
        return fail(err, "global hotkeys are not supported on this platform");
    }
    void unregister() override {}
};

#endif  // defined(__linux__)

// ---------------------------------------------------------------------------
// IPlatform implementation
// ---------------------------------------------------------------------------

class LinuxPlatform final : public IPlatform {
public:
    LinuxPlatform(
        std::unique_ptr<IHotkey> hotkey, std::function<void()> poll,
        std::function<std::vector<int>()> pollFds,
        std::function<std::optional<int64_t>()> pollTimeout, bool audibleBell,
        StartupDecision startup)
        : hotkey_(std::move(hotkey)),
          poll_(std::move(poll)),
          pollFds_(std::move(pollFds)),
          pollTimeout_(std::move(pollTimeout)),
          audibleBell_(audibleBell),
          startup_(startup) {}

    PlatformCapabilities capabilities() const override {
        // Unknown only happens when createPlatform() runs before SDL_Init (it
        // does not today, but the ordering is not part of the interface): a
        // non-Wayland session keeps the historical X11 assumption.
        const bool x11 = isX11Backend(startup_);
        const bool wayland = startup_.waylandSession;

        PlatformCapabilities caps;
        // The selected hotkey backend: XGrabKey on X11, or the asynchronous
        // GlobalShortcuts portal on Wayland when dbus-1 was compiled in.
        caps.hotkey = hotkey_ != nullptr && (x11 || wayland);
        caps.screenBounds = true;
        // Linux has no separate application-level activation implementation;
        // the method is a no-op, so report false instead of overclaiming it.
        // Focus comes from SDL_RaiseWindow and the window manager.
        caps.activateApp = false;
        // True when at least one event source has to be drained: the X11 or
        // portal hotkey pump, or the D-Bus tray connection (which also exists
        // under Wayland, so this cannot be gated on the X11 backend alone).
        caps.pollEvents = static_cast<bool>(poll_) || linuxTrayCompiledIn();
        // SDL/compositors already round and shadow windows on Linux.
        caps.windowChrome = false;
        caps.audibleBell = audibleBell_;
        // Real StatusNotifierItem when built with dbus-1, otherwise false.
        caps.tray = linuxTrayCompiledIn();
        // D-Bus org.freedesktop.Notifications when built with dbus-1. The
        // flag reports the backend, not a running daemon: notify() returns
        // false when the service name has no owner.
        caps.notifications = linuxNotificationsCompiledIn();
        // Placement: only X11 lets the app move its own toplevel. Layer-shell
        // is still a deferred seam (see the top of this file); the portal
        // covers hotkeys only.
        caps.nativePlacement = x11;
        caps.alwaysOnTop = backendSupportsAlwaysOnTop(startup_);
#if defined(POPTERM_HAVE_WAYLAND)
        const bool waylandClientCompiled = true;
        const bool protocolBound =
            waylandActivation_ && waylandActivation_->protocolBound();
        // Native Wayland hands interactive moves to the compositor after the
        // app's own drag threshold (xdg_toplevel.move).
        caps.compositorMove = waylandMove_ && waylandMove_->available();
#else
        const bool waylandClientCompiled = false;
        const bool protocolBound = false;
#endif
        caps.layerShell = false;
        caps.globalShortcutsPortal =
            wayland && linuxGlobalShortcutsCompiledIn() && hotkey_ != nullptr;
        caps.xdgActivation = waylandActivationAvailable(
            wayland, waylandClientCompiled, protocolBound);
        return caps;
    }

    // The selected backend: XGrabKey on X11, or the GlobalShortcuts portal on
    // Wayland when compiled in. Null when neither backend is available.
    IHotkey* hotkey() override {
        return (isX11Backend(startup_) || startup_.waylandSession)
                   ? hotkey_.get()
                   : nullptr;
    }

    Rect activeScreenUsableBounds() override {
        // Wayland has no global pointer position (SDL falls back to
        // window-relative coordinates) and its toplevels do not report a real
        // position, so follow the display SDL last saw the window on.
        if (startup_.waylandSession) {
            return windowDisplayUsableBounds(window_);
        }
        return queryActiveScreenUsableBounds();
    }

    Rect usableBoundsForRect(const Rect& rect) override {
        if (startup_.waylandSession) {
            const Rect bounds = windowDisplayUsableBounds(window_);
            if (bounds.w > 0 && bounds.h > 0) return bounds;
        }
        return displayUsableBoundsContaining(rect);
    }

    ActivationOutcome activateWindow(SDL_Window* window,
                                     std::string_view activationToken) override {
#if defined(POPTERM_HAVE_WAYLAND)
        if (!waylandActivation_) return ActivationOutcome::Unavailable;
        return waylandActivation_->activate(window, activationToken);
#else
        (void)window;
        (void)activationToken;
        return ActivationOutcome::Unavailable;
#endif
    }

    void attachWindow(SDL_Window* window) override {
        window_ = window;
#if defined(POPTERM_HAVE_WAYLAND)
        if (!window) return;
        const char* driver = SDL_GetCurrentVideoDriver();
        if (!driver || std::strcmp(driver, "wayland") != 0) return;
        if (!waylandMove_) {
            auto move = std::make_unique<WaylandWindowMove>(window);
            // Keep the helper even before any seat exists: a headless
            // session may add the seat (and pointer) after startup, and the
            // registry listener binds it when it appears.
            if (move->attached()) waylandMove_ = std::move(move);
        }
        if (!waylandActivation_) {
            auto activation = std::make_unique<WaylandActivation>(window);
            if (activation->available()) {
                waylandActivation_ = std::move(activation);
            }
        }
#else
        (void)window;
#endif
    }

    bool startWindowMove(SDL_Window* window) override {
#if defined(POPTERM_HAVE_WAYLAND)
        return waylandMove_ && waylandMove_->start(window);
#else
        (void)window;
        return false;
#endif
    }

    void pollEvents() override {
        // Two independent sources: the hotkey backend connection (X11 grab or
        // Wayland portal session) and the D-Bus tray, whose queued menu events
        // are dispatched here. The tray must be pumped under Wayland too.
        if (poll_) poll_();
        if (tray_) tray_->pollEvents();
    }

    std::vector<int> eventFds() const override {
        std::vector<int> fds;
        if (pollFds_) {
            std::vector<int> hotkeyFds = pollFds_();
            fds.insert(fds.end(), hotkeyFds.begin(), hotkeyFds.end());
        }
        if (tray_) {
            std::vector<int> trayFds = tray_->eventFds();
            fds.insert(fds.end(), trayFds.begin(), trayFds.end());
        }
        return fds;
    }

    std::optional<int64_t> nextEventTimeoutMs() const override {
        if (!pollTimeout_) return std::nullopt;
        return pollTimeout_();
    }

    bool beep() override {
#if defined(__linux__)
        // XBell through a throwaway connection: bells are rare, and this works
        // even when the hotkey grab failed (X11/Wayland with XWayland). A
        // session without an X display has no XBell path; report that so the
        // caller can fall back to visible attention and warn once.
        Display* display = XOpenDisplay(nullptr);
        if (!display) return false;
        const int result = XBell(display, 0);
        XFlush(display);
        XCloseDisplay(display);
        return result != 0;
#else
        return false;
#endif
    }

    std::string processCwd(int pid) override {
        return processWorkingDirectory(pid);
    }

    bool notify(std::string_view title, std::string_view body) override {
        return sendLinuxNotification(title, body);
    }

    ITray* tray() override { return tray_.get(); }

private:
    SDL_Window* window_ = nullptr;
    std::unique_ptr<IHotkey> hotkey_;
    std::function<void()> poll_;
    std::function<std::vector<int>()> pollFds_;
    std::function<std::optional<int64_t>()> pollTimeout_;
    std::unique_ptr<ITray> tray_ = createLinuxTray();
#if defined(POPTERM_HAVE_WAYLAND)
    std::unique_ptr<WaylandWindowMove> waylandMove_;
    std::unique_ptr<WaylandActivation> waylandActivation_;
#endif
    bool audibleBell_ = false;
    StartupDecision startup_{};
};

}  // namespace

std::unique_ptr<IPlatform> createPlatform() {
    std::unique_ptr<IHotkey> hotkey;
    std::function<void()> poll;
    std::function<std::vector<int>()> pollFds;
    std::function<std::optional<int64_t>()> pollTimeout;
    bool audibleBell = false;
    StartupDecision startup;

#if defined(__linux__)
    const char* const driver = SDL_GetCurrentVideoDriver();
    const char* const waylandDisplay = std::getenv("WAYLAND_DISPLAY");
    const char* const xwayland = std::getenv("POPTERM_XWAYLAND");
    startup = decideStartup(driver ? driver : "",
                            waylandDisplay ? waylandDisplay : "",
                            xwayland ? xwayland : "");
    const std::string guidance = startupGuidanceMessage(startup);
    if (!guidance.empty()) logInfo("{}", guidance.c_str());

    if (isX11Backend(startup)) {
        auto x11Hotkey = std::make_unique<X11Hotkey>();
        X11Hotkey* rawHotkey = x11Hotkey.get();
        hotkey = std::move(x11Hotkey);
        // The pump is inert until registerHotkey() succeeds and again after
        // unregister(), so no X11 connection is opened before a grab.
        poll = [rawHotkey]() { rawHotkey->pump(); };
        pollFds = [rawHotkey]() { return rawHotkey->eventFds(); };
    } else if (startup.waylandSession && linuxGlobalShortcutsCompiledIn()) {
        auto portalHotkey = std::make_unique<LinuxPortalHotkey>();
        LinuxPortalHotkey* rawPortal = portalHotkey.get();
        hotkey = std::move(portalHotkey);
        poll = [rawPortal]() { rawPortal->poll(); };
        pollFds = [rawPortal]() { return rawPortal->eventFds(); };
        pollTimeout = [rawPortal]() { return rawPortal->nextTimeoutMs(); };
    } else if (startup.waylandSession) {
        logWarn("wayland: GlobalShortcuts portal disabled (built without "
                "dbus-1); bind `popterm --toggle` in desktop settings or set "
                "POPTERM_XWAYLAND=1");
    }
    // XBell is available whenever a display can be opened; the capability is a
    // startup snapshot, while beep() keeps its per-call connection attempt.
    audibleBell = canOpenX11Display();
#else
    startup.driver = VideoDriverKind::Other;  // stub backend: nothing works
    hotkey = std::make_unique<UnsupportedHotkey>();
    // No platform event source on the stub backend.
#endif

    return std::make_unique<LinuxPlatform>(
        std::move(hotkey), std::move(poll), std::move(pollFds),
        std::move(pollTimeout), audibleBell, startup);
}

bool platformPrimarySelectionAvailable(SDL_Window* window) {
    const char* driver = SDL_GetCurrentVideoDriver();
    const VideoDriverKind kind =
        classifyVideoDriver(driver ? driver : "");
    if (kind == VideoDriverKind::X11) {
        return primarySelectionSupported(false, kind, false, false);
    }
#if defined(POPTERM_HAVE_WAYLAND)
    if (kind == VideoDriverKind::Wayland) {
        const bool available = waylandPrimarySelectionAvailable(window);
        return primarySelectionSupported(false, kind, true, available);
    }
#else
    (void)window;
#endif
    return primarySelectionSupported(false, kind, false, false);
}

}  // namespace pt
