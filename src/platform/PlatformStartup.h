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

// True when the platform should animate window geometry by resizing the
// toplevel on every animation frame. Wayland toplevel sizes are compositor
// owned, and X11 per-frame resizing churns the Vulkan swapchain and grows its
// memory; both run the scale animation as a renderer transform inside a
// fixed-size window instead. macOS and other drivers keep toplevel resizing.
bool windowResizeAnimationSupported(std::string_view videoDriver);

// True when SDL's Vulkan renderer is running on the Wayland video driver.
// SDL 3.4.2 implements vsync through Mesa's FIFO present mode (wp_fifo_v1
// commit barriers). Destroying and quickly recreating the xdg_surface on
// hide/show then leaves the nil-buffer commit behind a pending barrier, so the
// compositor rejects the new role with xdg_wm_base error 4 ("wl_surface
// already has a buffer committed"). Disabling renderer vsync on that pair uses
// a non-FIFO present mode; the app already paces its own animation frames.
bool waylandVulkanNeedsVsyncWorkaround(std::string_view videoDriver,
                                       std::string_view rendererName);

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

// Scoped libdecor plugin isolation for the SDL_Init call on Linux.
//
// SDL 3.4.2 initializes libdecor's plugin during SDL_Init even when the
// documented SDL_HINT_VIDEO_WAYLAND_ALLOW_LIBDECOR / PREFER_LIBDECOR hints
// disable decorations beforehand. On a GNOME Wayland session that dlopens
// libdecor-gtk and the GTK/cairo/pango stack, adding tens of milliseconds to
// startup and ~26 MiB RSS to the hidden resident even though popterm's
// windows are borderless. libdecor exposes LIBDECOR_PLUGIN_DIR as its only
// switch, so this scope points it at a path that cannot be a plugin
// directory while SDL_Init runs, then restores the original value. libdecor
// prints the no-plugin result on stderr; the scope captures stderr for the
// same interval, drops those known lines and forwards everything else.
//
// The scope only wraps SDL_Init: plugin discovery happens inside it on SDL
// 3.4.2, and no shell child is spawned while it is active (prewarm spawns
// before SDL_Init; later tabs spawn after it), so the temporary value never
// reaches a shell. It is a no-op on non-Linux builds. Recheck this boundary
// when upgrading SDL or libdecor; see docs/limitations.md.
class PlatformStartupScope {
public:
    PlatformStartupScope();
    ~PlatformStartupScope();
    PlatformStartupScope(const PlatformStartupScope&) = delete;
    PlatformStartupScope& operator=(const PlatformStartupScope&) = delete;

    // True when LIBDECOR_PLUGIN_DIR was overridden for this scope.
    bool applied() const noexcept { return applied_; }

private:
    bool applied_ = false;
#if defined(__linux__)
    bool hadPluginDir_ = false;
    std::string savedPluginDir_;
    int savedStderr_ = -1;
    int captureFd_ = -1;
#endif
};

// Sets SDL's application metadata (name, version, desktop app id) before
// SDL_Init, so the Wayland xdg_toplevel app_id and activation tokens match
// popterm.desktop. Returns false and logs one warning on failure.
bool applyPlatformAppIdentity();

}  // namespace pt
