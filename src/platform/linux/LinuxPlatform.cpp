// Linux platform layer: SDL screen geometry plus a global hotkey backend.
//
// X11: a dedicated Xlib connection (independent of SDL's) owns the hotkey
// grab; the main loop drains its events through Platform::pollEvents. The
// whole grab lives on the main thread, so the callback is invoked from the
// thread that calls pollEvents().
//
// Wayland: the compositor protocol has no global hotkey mechanism usable by a
// regular toplevel, so registration fails with an actionable message pointing
// at the IPC fallback (`popterm --toggle` bound in the desktop's shortcut
// settings). This file deliberately does not depend on Wayland protocols.

#include "platform/IPlatform.h"

#include <SDL3/SDL.h>

#if defined(__linux__)
#include <X11/Xlib.h>
#include <X11/keysym.h>
#endif

#include <algorithm>
#include <cctype>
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
        logWarn("no usable display bounds available (SDL: %s)", SDL_GetError());
        return Rect{};
    }
    return Rect{bounds.x, bounds.y, bounds.w, bounds.h};
}

void setError(std::string* err, std::string message) {
    if (err) *err = std::move(message);
}

bool fail(std::string* err, std::string message) {
    logWarn("%s", message.c_str());
    setError(err, std::move(message));
    return false;
}

#if defined(__linux__)

// ---------------------------------------------------------------------------
// X11 hotkey backend
// ---------------------------------------------------------------------------

// Wayland fallback text. Kept verbatim so the UI can show it unchanged.
constexpr const char* kWaylandHotkeyError =
    "global hotkeys are not available on Wayland; bind `popterm --toggle` in "
    "your desktop's keyboard shortcut settings (GNOME: Settings > Keyboard > "
    "Custom Shortcuts)";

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
                        std::function<void()> cb,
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
        logInfo("registered global hotkey %s (X11)",
                hotkeyToString(spec).c_str());
        return true;
    }

    void unregister() override { release(); }

    // Drains pending X11 events without blocking. Called from the main loop
    // through Platform::pollEvents; a no-op until a grab has been registered.
    void pump() {
        if (!display_) return;
        while (XPending(display_) > 0) {
            XEvent event;
            XNextEvent(display_, &event);
            if (event.type == KeyPress && callback_) callback_();
        }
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
    std::function<void()> callback_;
};

#else  // !defined(__linux__)

// Fallback used when this file is inspected/compiled outside Linux (the macOS
// build uses MacPlatform.mm instead). Keeps the translation unit parseable and
// reports the missing backend clearly if it is ever linked in.
class UnsupportedHotkey final : public IHotkey {
public:
    bool registerHotkey(const HotkeySpec& /*spec*/,
                        std::function<void()> /*cb*/,
                        std::string* err) override {
        return fail(err, "global hotkeys are not supported on this platform");
    }
    void unregister() override {}
};

#endif  // defined(__linux__)

}  // namespace

std::unique_ptr<Platform> createPlatform() {
    auto platform = std::make_unique<Platform>();

    platform->activeScreenUsableBounds = []() {
        return queryActiveScreenUsableBounds();
    };

    // SDL_RaiseWindow plus the window manager's own _NET_ACTIVE_WINDOW
    // handling already focus the window, so no extra hook is needed.
    platform->activateApp = []() {};

#if defined(__linux__)
    auto hotkey = std::make_unique<X11Hotkey>();
    X11Hotkey* rawHotkey = hotkey.get();
    platform->hotkey = std::move(hotkey);
    // Install the X11 pump only for the X11 backend (an as-yet unknown driver
    // is allowed, since SDL may be initialized after createPlatform). The pump
    // is inert until registerHotkey() succeeds and again after unregister();
    // under Wayland registration always fails, so pollEvents stays empty and
    // no X11 connection is ever opened.
    const char* driver = SDL_GetCurrentVideoDriver();
    if (!driver || std::strcmp(driver, "x11") == 0) {
        platform->pollEvents = [rawHotkey]() { rawHotkey->pump(); };
    }
    // XBell through a throwaway connection: bells are rare, and this works even
    // when the hotkey grab failed (Wayland/XWayland).
    platform->beep = []() {
        Display* display = XOpenDisplay(nullptr);
        if (!display) return;
        XBell(display, 0);
        XFlush(display);
        XCloseDisplay(display);
    };
#else
    platform->hotkey = std::make_unique<UnsupportedHotkey>();
    // No platform event source on the stub backend.
#endif

    // SDL/compositors already round and shadow windows on Linux.
    platform->applyWindowChrome = nullptr;

    return platform;
}

}  // namespace pt
