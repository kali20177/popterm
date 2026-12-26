// IPlatform/ITray seam: capability queries, no-op defaults and the tray hook.
// Also covers the pure Wayland/XWayland startup decision, which is compiled on
// every platform (no Linux session or SDL window required), and the
// process-working-directory query.
#include <unistd.h>

#include <SDL3/SDL.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "core/AppIdentity.h"
#include "platform/DisplayBounds.h"
#include "platform/IPlatform.h"
#include "platform/PlatformStartup.h"
#include "platform/ProcessCwd.h"
#if defined(__linux__)
#include "platform/linux/WaylandWindowMove.h"
#endif

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,   \
                         __LINE__, #cond);                                \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

// Only capabilities() is overridden: every other method must come from the
// interface's safe no-op defaults.
class MinimalPlatform final : public IPlatform {
public:
    PlatformCapabilities capabilities() const override { return caps_; }

    void setCapabilities(const PlatformCapabilities& caps) { caps_ = caps; }

private:
    PlatformCapabilities caps_{};
};

// A backend with a working audible path: beep() reports success so App can
// distinguish "rang" from "no path" and choose visible fallback.
class BeepPlatform final : public IPlatform {
public:
    PlatformCapabilities capabilities() const override {
        PlatformCapabilities caps;
        caps.audibleBell = true;
        return caps;
    }
    bool beep() override { return true; }
};

// Overriding the methods here is enough to plug a backend into the tray seam.
class RecordingTray final : public ITray {
public:
    void setActions(TrayActions value) override { actions = std::move(value); }
    void setTooltip(std::string_view text) override { tooltip = text; }
    void setTitle(std::string_view text) override { title = text; }
    void setUpdateAvailable(std::string_view value) override {
        updateVersion = value;
    }
    void pollEvents() override { ++polls; }
    void setVisible(bool value) override { visible = value; }

    TrayActions actions;
    std::string tooltip;
    std::string title;
    std::string updateVersion;
    int polls = 0;
    bool visible = false;
};

// A platform whose tray() exposes a real backend instead of the nullptr
// default.
class TrayPlatform final : public IPlatform {
public:
    PlatformCapabilities capabilities() const override {
        PlatformCapabilities caps;
        caps.tray = true;
        return caps;
    }

    ITray* tray() override { return &tray_; }

    RecordingTray& recorded() { return tray_; }

private:
    RecordingTray tray_;
};

void testCapabilitiesDefaultFalse() {
    MinimalPlatform platform;
    const PlatformCapabilities caps = platform.capabilities();
    CHECK(!caps.hotkey);
    CHECK(!caps.screenBounds);
    CHECK(!caps.activateApp);
    CHECK(!caps.pollEvents);
    CHECK(!caps.windowChrome);
    CHECK(!caps.audibleBell);
    CHECK(!caps.tray);
    CHECK(!caps.notifications);
    CHECK(!caps.nativePlacement);
    CHECK(!caps.alwaysOnTop);
    CHECK(!caps.compositorMove);
    CHECK(!caps.layerShell);
    CHECK(!caps.globalShortcutsPortal);
    CHECK(!caps.xdgActivation);
}

void testCapabilitiesCanBeSet() {
    PlatformCapabilities caps;
    caps.hotkey = true;
    caps.screenBounds = true;
    caps.activateApp = true;
    caps.pollEvents = true;
    caps.windowChrome = true;
    caps.audibleBell = true;
    caps.tray = true;
    caps.notifications = true;
    caps.nativePlacement = true;
    caps.alwaysOnTop = true;
    caps.compositorMove = true;
    caps.layerShell = true;
    caps.globalShortcutsPortal = true;
    caps.xdgActivation = true;

    MinimalPlatform platform;
    platform.setCapabilities(caps);
    const PlatformCapabilities got = platform.capabilities();
    CHECK(got.hotkey);
    CHECK(got.screenBounds);
    CHECK(got.activateApp);
    CHECK(got.pollEvents);
    CHECK(got.windowChrome);
    CHECK(got.audibleBell);
    CHECK(got.tray);
    CHECK(got.notifications);
    CHECK(got.nativePlacement);
    CHECK(got.alwaysOnTop);
    CHECK(got.compositorMove);
    CHECK(got.layerShell);
    CHECK(got.globalShortcutsPortal);
    CHECK(got.xdgActivation);
}

void testDefaultMethodsAreSafeNoOps() {
    MinimalPlatform platform;

    // None of these may crash or require an SDL window.
    platform.activateApp();
    CHECK(platform.activateWindow(nullptr, "token") ==
          ActivationOutcome::Unavailable);
    CHECK(platform.activateWindow(nullptr, {}) ==
          ActivationOutcome::Unavailable);
    platform.attachWindow(nullptr);
    CHECK(!platform.startWindowMove(nullptr));
    platform.pollEvents();
    CHECK(platform.eventFds().empty());
    CHECK(!platform.nextEventTimeoutMs().has_value());
    platform.applyWindowChrome(nullptr, 12, true);
    // No backend: beep() reports false so the app warns once and shows the
    // visible fallback instead of failing silently. A backend that implements
    // it reports success.
    CHECK(!platform.beep());
    BeepPlatform beeping;
    CHECK(beeping.capabilities().audibleBell);
    CHECK(beeping.beep());
    // No backend, no permission: the notification call is a false no-op, so
    // the caller can fall back to the in-app attention border/flash.
    CHECK(!platform.notify("title", "body"));
    CHECK(!platform.notify("", ""));

    CHECK(platform.hotkey() == nullptr);
    CHECK(platform.tray() == nullptr);
    CHECK(platform.activeScreenUsableBounds() == Rect{});
    // The default backend cannot read another process's directory.
    CHECK(platform.processCwd(::getpid()).empty());
}

// The real query reads the process's own view: this process's pid must report
// exactly what getcwd() says. Failures are empty strings, never errors.
void testProcessWorkingDirectory() {
    char buffer[4096]{};
    CHECK(::getcwd(buffer, sizeof(buffer)) != nullptr);
    const std::string expected(buffer);

    const std::string actual = processWorkingDirectory(::getpid());
    if (actual != expected) {
        std::fprintf(stderr,
                     "processWorkingDirectory: expected \"%s\", got \"%s\"\n",
                     expected.c_str(), actual.c_str());
        ++gFailures;
    }

    // A pid that cannot exist, and the invalid values: empty, no throw and no
    // log line.
    CHECK(processWorkingDirectory(std::numeric_limits<int>::max()).empty());
    CHECK(processWorkingDirectory(0).empty());
    CHECK(processWorkingDirectory(-1).empty());
}

void testTrayDefaultsAreNoOps() {
    RecordingTray tray;
    ITray* base = &tray;
    base->setActions(TrayActions{});
    base->setTitle("popterm");
    base->pollEvents();
    base->setVisible(true);
    base->setTooltip("popterm");
    base->setUpdateAvailable("0.0.3");
    CHECK(tray.title == "popterm");
    CHECK(tray.polls == 1);
    CHECK(tray.visible);
    CHECK(tray.tooltip == "popterm");
    CHECK(tray.updateVersion == "0.0.3");
    CHECK(!tray.actions.toggle);
    CHECK(!tray.actions.settings);
    CHECK(!tray.actions.checkUpdate);
    CHECK(!tray.actions.quit);

    // A bare ITray keeps every default no-op usable for a backend that only
    // needs part of the surface.
    ITray defaults;
    defaults.setActions(TrayActions{});
    defaults.setTitle("ignored");
    defaults.setTooltip("ignored");
    defaults.setUpdateAvailable("ignored");
    defaults.pollEvents();
    defaults.setVisible(true);
}

void testTrayActionsDispatch() {
    int toggles = 0;
    int settings = 0;
    int checks = 0;
    int quits = 0;

    TrayActions actions;
    actions.toggle = [&toggles]() { ++toggles; };
    actions.settings = [&settings]() { ++settings; };
    actions.checkUpdate = [&checks]() { ++checks; };
    actions.quit = [&quits]() { ++quits; };

    actions.toggle();
    actions.toggle();
    actions.settings();
    actions.checkUpdate();
    actions.quit();
    CHECK(toggles == 2);
    CHECK(settings == 1);
    CHECK(checks == 1);
    CHECK(quits == 1);

    // An empty TrayActions is the documented way to clear callbacks; every
    // member is a default-constructed std::function.
    TrayActions empty;
    CHECK(!empty.toggle);
    CHECK(!empty.settings);
    CHECK(!empty.checkUpdate);
    CHECK(!empty.quit);
}

void testTrayBackendReceivesCalls() {
    TrayPlatform platform;
    CHECK(platform.capabilities().tray);

    ITray* tray = platform.tray();
    CHECK(tray != nullptr);
    CHECK(tray == platform.tray());

    int clicks = 0;
    int checks = 0;
    TrayActions actions;
    actions.toggle = [&clicks]() { ++clicks; };
    actions.checkUpdate = [&checks]() { ++checks; };
    tray->setActions(std::move(actions));
    CHECK(platform.recorded().actions.toggle);
    CHECK(platform.recorded().actions.checkUpdate);
    platform.recorded().actions.toggle();
    platform.recorded().actions.checkUpdate();
    CHECK(clicks == 1);
    CHECK(checks == 1);

    tray->setTitle("popterm");
    tray->setTooltip("show/hide");
    tray->setUpdateAvailable("0.0.3");
    tray->setUpdateAvailable("");
    tray->setVisible(true);
    tray->pollEvents();
    CHECK(platform.recorded().title == "popterm");
    CHECK(platform.recorded().tooltip == "show/hide");
    CHECK(platform.recorded().updateVersion.empty());
    CHECK(platform.recorded().visible);
    CHECK(platform.recorded().polls == 1);

    // Clearing the actions makes the menu a no-op before teardown.
    tray->setActions({});
    CHECK(!platform.recorded().actions.toggle);
    CHECK(!platform.recorded().actions.checkUpdate);
    CHECK(clicks == 1);
}

void testVirtualDestructor() {
    // unique_ptr<IPlatform> must destroy the concrete subclass through the
    // interface vtable; the sanitizer builds catch a non-virtual destructor.
    std::unique_ptr<IPlatform> platform = std::make_unique<MinimalPlatform>();
    CHECK(platform != nullptr);
    platform.reset();
    CHECK(platform == nullptr);

    std::unique_ptr<ITray> tray = std::make_unique<RecordingTray>();
    tray.reset();
    CHECK(tray == nullptr);
}

void testVideoDriverClassification() {
    CHECK(classifyVideoDriver("x11") == VideoDriverKind::X11);
    CHECK(classifyVideoDriver("X11") == VideoDriverKind::X11);
    CHECK(classifyVideoDriver("wayland") == VideoDriverKind::Wayland);
    CHECK(classifyVideoDriver("Wayland") == VideoDriverKind::Wayland);
    CHECK(classifyVideoDriver("") == VideoDriverKind::Unknown);
    CHECK(classifyVideoDriver("dummy") == VideoDriverKind::Other);
    CHECK(waylandVulkanNeedsVsyncWorkaround("wayland", "vulkan"));
    CHECK(waylandVulkanNeedsVsyncWorkaround("Wayland", "Vulkan"));
    CHECK(!waylandVulkanNeedsVsyncWorkaround("wayland", "opengl"));
    CHECK(!waylandVulkanNeedsVsyncWorkaround("x11", "vulkan"));
    CHECK(!waylandVulkanNeedsVsyncWorkaround("", ""));
    CHECK(!windowResizeAnimationSupported("wayland"));
    CHECK(!windowResizeAnimationSupported("X11"));
    CHECK(windowResizeAnimationSupported("cocoa"));
    CHECK(windowResizeAnimationSupported("dummy"));
    CHECK(windowResizeAnimationSupported(""));
}

void testXWaylandFlagParsing() {
    CHECK(envFlagEnabled("1"));
    CHECK(envFlagEnabled("true"));
    CHECK(envFlagEnabled("YES"));
    CHECK(envFlagEnabled("On"));
    CHECK(!envFlagEnabled(""));
    CHECK(!envFlagEnabled("0"));
    CHECK(!envFlagEnabled("false"));
    CHECK(!envFlagEnabled("no"));
    CHECK(!envFlagEnabled("x11"));
}

void testStartupDecision() {
    const StartupDecision x11 = decideStartup("x11", "", "");
    CHECK(x11.driver == VideoDriverKind::X11);
    CHECK(!x11.xwaylandRequested);
    CHECK(!x11.waylandSession);
    CHECK(x11.guidance == StartupGuidance::None);

    const StartupDecision wayland = decideStartup("wayland", "wayland-0", "");
    CHECK(wayland.driver == VideoDriverKind::Wayland);
    CHECK(wayland.waylandSession);
    CHECK(!wayland.xwaylandRequested);
    CHECK(wayland.guidance == StartupGuidance::WaylandFallback);

    // WAYLAND_DISPLAY is the fallback signal when SDL has not selected a
    // driver yet (e.g. createPlatform() called before SDL_Init).
    const StartupDecision preInit = decideStartup("", "wayland-1", "");
    CHECK(preInit.driver == VideoDriverKind::Unknown);
    CHECK(preInit.waylandSession);
    CHECK(preInit.guidance == StartupGuidance::WaylandFallback);

    const StartupDecision preInitX11 = decideStartup("", "", "");
    CHECK(!preInitX11.waylandSession);
    CHECK(preInitX11.guidance == StartupGuidance::None);

    // Before SDL_Init the forced fallback keeps the X11 capability path even
    // though WAYLAND_DISPLAY is set.
    const StartupDecision preInitXWayland = decideStartup("", "wayland-0", "1");
    CHECK(preInitXWayland.xwaylandRequested);
    CHECK(!preInitXWayland.waylandSession);
    CHECK(preInitXWayland.guidance == StartupGuidance::XWaylandActive);

    // The fallback is active only when SDL really selected x11.
    const StartupDecision xwayland = decideStartup("x11", "wayland-0", "1");
    CHECK(xwayland.xwaylandRequested);
    CHECK(!xwayland.waylandSession);
    CHECK(xwayland.guidance == StartupGuidance::XWaylandActive);

    const StartupDecision fallbackFailed =
        decideStartup("wayland", "wayland-0", "1");
    CHECK(fallbackFailed.xwaylandRequested);
    CHECK(fallbackFailed.waylandSession);
    CHECK(fallbackFailed.guidance == StartupGuidance::XWaylandUnavailable);

    const StartupDecision dummy = decideStartup("dummy", "", "");
    CHECK(dummy.driver == VideoDriverKind::Other);
    CHECK(!dummy.waylandSession);
    CHECK(dummy.guidance == StartupGuidance::None);
}

void testBackendClassification() {
    CHECK(isX11Backend(decideStartup("x11", "", "")));
    // Before SDL_Init a non-Wayland session keeps the X11 assumption.
    CHECK(isX11Backend(decideStartup("", "", "")));
    CHECK(!isX11Backend(decideStartup("wayland", "", "")));
    CHECK(!isX11Backend(decideStartup("", "wayland-0", "")));
    CHECK(!isX11Backend(decideStartup("dummy", "", "")));
    // XWayland is the same X11 backend once SDL selected it.
    CHECK(isX11Backend(decideStartup("x11", "wayland-0", "1")));
    // ... and also before SDL_Init, because the hint forces x11.
    CHECK(isX11Backend(decideStartup("", "wayland-0", "1")));
}

#if defined(__linux__)
void testWaylandMoveLateSeatState() {
    // No seat global at startup: the helper must stay attached so a seat
    // that appears later can be bound.
    const bool attached = waylandMoveAttached(true, true, false);
    CHECK(attached);
    CHECK(!waylandMoveAvailable(attached, false, false));

    // Seat arrives, then the pointer capability follows.
    CHECK(!waylandMoveAvailable(attached, true, false));
    CHECK(waylandMoveAvailable(attached, true, true));

    // Removing and recreating the seat tracks availability dynamically.
    CHECK(!waylandMoveAvailable(attached, false, false));
    CHECK(!waylandMoveAvailable(attached, false, true));
    CHECK(waylandMoveAvailable(attached, true, true));

    // Roundtrip/flush failure or a missing display/registry disables it.
    const bool disabled = waylandMoveAttached(true, true, true);
    CHECK(!disabled);
    CHECK(!waylandMoveAvailable(disabled, true, true));
    CHECK(!waylandMoveAttached(false, true, false));
    CHECK(!waylandMoveAttached(true, false, false));
}
#endif

void testWaylandActivationHelpers() {
    CHECK(!waylandActivationAvailable(false, true, true));
    CHECK(!waylandActivationAvailable(true, false, true));
    CHECK(!waylandActivationAvailable(true, true, false));
    CHECK(waylandActivationAvailable(true, true, true));

    CHECK(!waylandActivationTargetReady(false, true, true));
    CHECK(!waylandActivationTargetReady(true, false, true));
    CHECK(!waylandActivationTargetReady(true, true, false));
    CHECK(waylandActivationTargetReady(true, true, true));
}

void testBackendAlwaysOnTopSupport() {
    // Plain Wayland's xdg-shell cannot keep a toplevel above others.
    CHECK(!backendSupportsAlwaysOnTop(decideStartup("wayland", "", "")));
    CHECK(!backendSupportsAlwaysOnTop(
        decideStartup("wayland", "wayland-0", "1")));
    // X11 and XWayland (native X11 placement) can.
    CHECK(backendSupportsAlwaysOnTop(decideStartup("x11", "", "")));
    CHECK(backendSupportsAlwaysOnTop(
        decideStartup("x11", "wayland-0", "1")));
    CHECK(backendSupportsAlwaysOnTop(decideStartup("", "", "")));
}

void testPrimarySelectionSupport() {
    // macOS has no primary selection regardless of any driver/probe values.
    CHECK(!primarySelectionSupported(true, VideoDriverKind::X11, true, true));
    CHECK(!primarySelectionSupported(true, VideoDriverKind::Wayland, true,
                                     true));

    // X11 and XWayland always provide one.
    CHECK(primarySelectionSupported(false, VideoDriverKind::X11, false,
                                    false));
    CHECK(primarySelectionSupported(false, VideoDriverKind::X11, true, true));

    // Native Wayland needs a successful probe and the compositor global.
    CHECK(primarySelectionSupported(false, VideoDriverKind::Wayland, true,
                                    true));
    CHECK(!primarySelectionSupported(false, VideoDriverKind::Wayland, true,
                                     false));
    CHECK(!primarySelectionSupported(false, VideoDriverKind::Wayland, false,
                                     true));
    CHECK(!primarySelectionSupported(false, VideoDriverKind::Wayland, false,
                                     false));

    // Headless/other/unknown drivers have no OS primary selection.
    CHECK(!primarySelectionSupported(false, VideoDriverKind::Other, true,
                                     true));
    CHECK(!primarySelectionSupported(false, VideoDriverKind::Unknown, true,
                                     true));
}

void testGuidanceMessages() {
    const std::string wayland =
        startupGuidanceMessage(decideStartup("wayland", "", ""));
    CHECK(wayland.find("layer-shell") != std::string::npos);
    CHECK(wayland.find("GlobalShortcuts") != std::string::npos);
    CHECK(wayland.find("popterm --toggle") != std::string::npos);
    CHECK(wayland.find("POPTERM_XWAYLAND=1") != std::string::npos);

    const std::string failed =
        startupGuidanceMessage(decideStartup("wayland", "", "1"));
    CHECK(failed.find("XWayland") != std::string::npos);
    CHECK(failed.find("POPTERM_XWAYLAND=1") != std::string::npos);
    CHECK(failed.find("fell back to the wayland driver") !=
          std::string::npos);

    const std::string active =
        startupGuidanceMessage(decideStartup("x11", "", "1"));
    CHECK(active.find("XWayland") != std::string::npos);
    CHECK(active.find("XGrabKey") != std::string::npos);

    CHECK(startupGuidanceMessage(decideStartup("x11", "", "")).empty());
    CHECK(startupGuidanceMessage(decideStartup("dummy", "", "")).empty());
}

// SDL's explicit metadata is what Wayland turns into the xdg_toplevel
// app_id (and activation identity); it must match popterm.desktop and carry
// the version injected by CMake.
void testAppIdentityMetadata() {
    CHECK(applyPlatformAppIdentity());
    const char* name =
        SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_NAME_STRING);
    const char* version =
        SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_VERSION_STRING);
    const char* id =
        SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_IDENTIFIER_STRING);
    CHECK(name != nullptr);
    CHECK(name != nullptr && std::string_view(name) == kAppName);
    CHECK(version != nullptr);
    CHECK(version != nullptr && std::string_view(version) == POPTERM_VERSION);
    CHECK(id != nullptr);
    CHECK(id != nullptr && std::string_view(id) == kAppId);
    CHECK(std::string_view(kAppId) == "popterm");
    CHECK(std::string_view(kAppIconName) == "popterm");
}

void testStartupHintIsSafeToCall() {
    // A no-op on macOS; on Linux it only reads POPTERM_XWAYLAND and sets an
    // SDL hint. It must work before SDL_Init and must never throw/crash.
    applyPlatformStartupHints();
    CHECK(true);
}

#if defined(__linux__)
void testXWaylandHintPrefersX11ThenWayland() {
    // Linux-only: the fallback must reach SDL before SDL_Init as a driver
    // preference list, so XWayland is tried first and Wayland is still
    // available when XWayland is missing. No SDL subsystem is initialized by
    // this test.
    setenv("POPTERM_XWAYLAND", "1", 1);
    applyPlatformStartupHints();
    const char* hint = SDL_GetHint(SDL_HINT_VIDEO_DRIVER);
    CHECK(hint != nullptr);
    CHECK(hint != nullptr && std::string_view(hint) == "x11,wayland");
    unsetenv("POPTERM_XWAYLAND");
}

void testLibdecorPluginSkipScope() {
    const char* original = std::getenv("LIBDECOR_PLUGIN_DIR");
    const bool hadOriginal = original != nullptr;
    const std::string saved = hadOriginal ? std::string(original)
                                          : std::string();

    // An existing caller value is temporarily replaced, then restored.
    CHECK(::setenv("LIBDECOR_PLUGIN_DIR", "/keep/plugin/dir", 1) == 0);
    bool applied = false;
    bool duringIsDevNull = false;
    {
        PlatformStartupScope scope;
        applied = scope.applied();
        const char* during = std::getenv("LIBDECOR_PLUGIN_DIR");
        duringIsDevNull =
            during != nullptr && std::string_view(during) == "/dev/null";
    }
    CHECK(applied);
    CHECK(duringIsDevNull);
    const char* restored = std::getenv("LIBDECOR_PLUGIN_DIR");
    CHECK(restored != nullptr &&
          std::string_view(restored) == "/keep/plugin/dir");

    // An originally absent variable is left absent again.
    CHECK(::unsetenv("LIBDECOR_PLUGIN_DIR") == 0);
    bool unsetApplied = false;
    bool unsetDuringIsDevNull = false;
    {
        PlatformStartupScope scope;
        unsetApplied = scope.applied();
        const char* during = std::getenv("LIBDECOR_PLUGIN_DIR");
        unsetDuringIsDevNull =
            during != nullptr && std::string_view(during) == "/dev/null";
    }
    CHECK(unsetApplied);
    CHECK(unsetDuringIsDevNull);
    CHECK(std::getenv("LIBDECOR_PLUGIN_DIR") == nullptr);

    if (hadOriginal) {
        CHECK(::setenv("LIBDECOR_PLUGIN_DIR", saved.c_str(), 1) == 0);
    } else {
        CHECK(::unsetenv("LIBDECOR_PLUGIN_DIR") == 0);
    }
}

void testLibdecorNoiseIsFilteredFromStderr() {
    int fds[2] = {-1, -1};
    if (::pipe(fds) != 0) {
        CHECK(false);
        return;
    }
    const int savedStderr = ::dup(STDERR_FILENO);
    if (savedStderr < 0 || ::dup2(fds[1], STDERR_FILENO) < 0) {
        CHECK(false);
        if (savedStderr >= 0) ::close(savedStderr);
        ::close(fds[0]);
        ::close(fds[1]);
        return;
    }
    ::close(fds[1]);

    bool applied = false;
    {
        PlatformStartupScope scope;
        applied = scope.applied();
        // What libdecor writes with LIBDECOR_PLUGIN_DIR pointing at a
        // non-directory, followed by an unrelated diagnostic that must pass
        // through untouched.
        std::fputs("No plugins found, falling back on no decorations\n",
                   stderr);
        std::fputs("Couldn't open plugin directory: Not a directory\n",
                   stderr);
        std::fputs("SDL warning: keep me\n", stderr);
    }
    CHECK(::dup2(savedStderr, STDERR_FILENO) >= 0);
    ::close(savedStderr);

    char buffer[256];
    size_t total = 0;
    for (;;) {
        const ssize_t n =
            ::read(fds[0], buffer + total, sizeof(buffer) - 1 - total);
        if (n > 0) {
            total += static_cast<size_t>(n);
            if (total >= sizeof(buffer) - 1) break;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    ::close(fds[0]);
    buffer[total] = '\0';
    CHECK(applied);
    CHECK(std::string_view(buffer) == "SDL warning: keep me\n");
}
#endif

}  // namespace

// A pinned window belongs to the display it covers most, so deciding that needs
// no video driver. The pointer's display is only the fallback when the rect is
// on no display at all.
void testBestDisplayIndex() {
    const Rect displays[] = {{0, 0, 1920, 1080}, {1920, 0, 2560, 1440}};
    CHECK(bestDisplayIndex(Rect{1000, 100, 500, 300}, displays) == 0);
    CHECK(bestDisplayIndex(Rect{2000, 200, 500, 300}, displays) == 1);
    // Straddling both: 120px of it on the first display, 280px on the second.
    CHECK(bestDisplayIndex(Rect{1800, 0, 400, 300}, displays) == 1);
    CHECK(bestDisplayIndex(Rect{1920, 0, 100, 100}, displays) == 1);
    // Off every display: the caller falls back to the pointer's screen.
    CHECK(bestDisplayIndex(Rect{-5000, -5000, 100, 100}, displays) == -1);
    CHECK(bestDisplayIndex(Rect{}, std::span<const Rect>{}) == -1);
}

// When SDL's cached display for a window no longer resolves (a Wayland output
// removed while SDL kept its ID), the usable area falls back to the primary
// display and then to any existing display instead of an empty rect.
void testResolveDisplayUsableBounds() {
    constexpr Rect kPreferred{0, 0, 1920, 1080};
    constexpr Rect kPrimary{1920, 0, 1280, 720};
    constexpr Rect kOther{3200, 0, 800, 600};
    const Rect displays[] = {kPrimary, kOther};

    CHECK(resolveDisplayUsableBounds(kPreferred, kPrimary, displays) ==
          kPreferred);
    // The cached display vanished: use the primary display.
    CHECK(resolveDisplayUsableBounds(Rect{}, kPrimary, displays) == kPrimary);
    // Primary also empty: use the first remaining display.
    CHECK(resolveDisplayUsableBounds(Rect{}, Rect{}, displays) == kPrimary);
    const Rect onlyOther[] = {kOther};
    CHECK(resolveDisplayUsableBounds(Rect{0, 0, 0, 100}, Rect{0, 0, 100, 0},
                                     onlyOther) == kOther);
    // No display reports usable bounds: an empty rect is the only honest
    // answer; the controller keeps its own fallback.
    CHECK(resolveDisplayUsableBounds(Rect{}, Rect{},
                                     std::span<const Rect>{}) == Rect{});
    const Rect degenerate[] = {Rect{}, Rect{0, 0, -1, 10}};
    CHECK(resolveDisplayUsableBounds(Rect{}, Rect{}, degenerate) == Rect{});
}

int main() {
    testCapabilitiesDefaultFalse();
    testCapabilitiesCanBeSet();
    testDefaultMethodsAreSafeNoOps();
    testProcessWorkingDirectory();
    testTrayDefaultsAreNoOps();
    testTrayActionsDispatch();
    testTrayBackendReceivesCalls();
    testVirtualDestructor();
    testVideoDriverClassification();
    testXWaylandFlagParsing();
    testStartupDecision();
    testBackendClassification();
#if defined(__linux__)
    testWaylandMoveLateSeatState();
#endif
    testWaylandActivationHelpers();
    testBackendAlwaysOnTopSupport();
    testPrimarySelectionSupport();
    testResolveDisplayUsableBounds();
    testAppIdentityMetadata();
    testGuidanceMessages();
    testStartupHintIsSafeToCall();
#if defined(__linux__)
    testXWaylandHintPrefersX11ThenWayland();
    testLibdecorPluginSkipScope();
    testLibdecorNoiseIsFilteredFromStderr();
#endif

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
