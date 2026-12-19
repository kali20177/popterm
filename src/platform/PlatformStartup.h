// Linux/Wayland startup decisions and the pre-SDL_Init fallback hint.
//
// Wayland has no core protocol for global hotkeys or absolute placement of a
// regular toplevel. popterm therefore degrades in a fixed order (layer-shell
// placement -> GlobalShortcuts portal -> desktop shortcut + `popterm
// --toggle`), with XWayland as an explicit opt-in fallback. The decision logic
// here is pure and platform-neutral so it can be unit-tested on macOS; the
// SDL hint application is compiled only on Linux.
#pragma once

#include <string>
#include <string_view>

namespace pt {

// The SDL video driver selected by SDL_Init (SDL_GetCurrentVideoDriver()).
enum class VideoDriverKind {
    Unknown,  // SDL not initialized yet, or no driver name
    X11,
    Wayland,
    Other,    // e.g. "dummy", "kmsdrm"
};

// The driver name is compared case-insensitively because it comes from either
// SDL or the user's environment.
VideoDriverKind classifyVideoDriver(std::string_view driver);

// True for "1", "true", "yes" and "on" (case-insensitive). Used for
// POPTERM_XWAYLAND; any other value (including empty) disables the fallback.
bool envFlagEnabled(std::string_view value);

enum class StartupGuidance {
    None,                // X11/macOS/other: nothing to warn about
    WaylandFallback,     // plain Wayland: desktop shortcut or portal
    XWaylandUnavailable, // fallback requested but XWayland was unavailable
    XWaylandActive,      // fallback requested and SDL selected x11 first
};

struct StartupDecision {
    VideoDriverKind driver = VideoDriverKind::Unknown;
    bool xwaylandRequested = false;
    // The session is Wayland: either SDL selected the wayland driver, or SDL
    // is not initialized yet but WAYLAND_DISPLAY is set.
    bool waylandSession = false;
    StartupGuidance guidance = StartupGuidance::None;
};

// Pure resolver. `waylandDisplay` is the WAYLAND_DISPLAY value (empty when
// unset); `xwaylandValue` is the POPTERM_XWAYLAND value. An unknown driver
// plus a requested fallback is treated as the intended x11-first path, because
// applyPlatformStartupHints() runs before SDL_Init and lists x11 before
// wayland; once SDL_Init runs, the actual driver decides the guidance.
StartupDecision decideStartup(std::string_view sdlVideoDriver,
                              std::string_view waylandDisplay,
                              std::string_view xwaylandValue);

// True when the backend should behave like X11: SDL selected x11, or it has
// not selected a driver yet and this is not a Wayland session. Drives the
// hotkey/pollEvents/nativePlacement capability bits.
bool isX11Backend(const StartupDecision& decision);

// True when the selected video backend can keep a window above others.
// Plain Wayland's xdg-shell cannot; X11 and XWayland can.
bool backendSupportsAlwaysOnTop(const StartupDecision& decision);

// True when the active backend has a real primary selection (the X11 middle
// click buffer). macOS has none; X11 and XWayland always do; native Wayland
// requires the compositor to advertise zwp_primary_selection_device_manager_v1
// (`waylandQueryOk` is false when wayland-client is missing or the registry
// roundtrip failed). Other/unknown drivers have none. SDL's own primary API
// keeps an in-process string when the platform has no protocol, so callers
// must use this predicate instead of trusting its return value.
bool primarySelectionSupported(bool macOS, VideoDriverKind driver,
                               bool waylandQueryOk,
                               bool waylandProtocolPresent);

// The one actionable line logged at startup for the selected guidance. Returns
// an empty string for StartupGuidance::None.
std::string startupGuidanceMessage(const StartupDecision& decision);

// True when token-based Wayland activation is usable: a Wayland session,
// wayland-client compiled in, and xdg_activation_v1 bound from the registry.
// A Wayland driver alone is not enough: without the client library or the
// protocol global, capabilities().xdgActivation must stay false.
bool waylandActivationAvailable(bool waylandSession, bool waylandClientCompiled,
                                bool protocolBound);

// True when a Wayland window has the wl_surface and xdg-shell role objects
// xdg_activation_v1.activate targets. A child window can own a wl_surface
// before its xdg_toplevel exists (or while SDL delays showing it behind an
// unmapped parent), so callers must wait for this rather than trusting
// SDL_EVENT_WINDOW_SHOWN.
bool waylandActivationTargetReady(bool hasWlSurface, bool hasXdgSurface,
                                  bool hasXdgToplevel);

// Applies hints that must be set before SDL_Init(). On Linux,
// POPTERM_XWAYLAND=1 sets SDL_HINT_VIDEO_DRIVER="x11,wayland": XWayland is
// preferred, but SDL falls back to the Wayland driver when XWayland is not
// available. On every other platform this is a no-op.
void applyPlatformStartupHints();

// Sets SDL's application metadata (name, version, desktop app id) before
// SDL_Init, so the Wayland xdg_toplevel app_id and activation tokens match
// popterm.desktop. Returns false and logs one warning on failure.
bool applyPlatformAppIdentity();

}  // namespace pt
