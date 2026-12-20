#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include "platform/PlatformStartup.h"

#include <SDL3/SDL.h>

#if defined(__linux__)
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "core/AppIdentity.h"
#include "core/Log.h"

namespace pt {
namespace {

char lowerAscii(char c) {
    return static_cast<char>(
        std::tolower(static_cast<unsigned char>(c)));
}

bool equalsIgnoreCase(std::string_view a, std::string_view b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [](char x, char y) {
                          return lowerAscii(x) == lowerAscii(y);
                      });
}

#if defined(__linux__)
// libdecor emits these lines when plugin discovery finds nothing; they are
// the expected result of the scoped plugin-directory override, not a
// diagnostic the user needs on stderr.
bool isLibdecorPluginNoise(std::string_view line) {
    while (!line.empty() &&
           (line.back() == '\n' || line.back() == '\r')) {
        line.remove_suffix(1);
    }
    constexpr std::string_view kNoPlugins =
        "No plugins found, falling back on no decorations";
    constexpr std::string_view kOpenDirectory =
        "Couldn't open plugin directory:";
    return line.starts_with(kNoPlugins) || line.starts_with(kOpenDirectory);
}

void writeStderr(std::string_view bytes) {
    size_t offset = 0;
    while (offset < bytes.size()) {
        const ssize_t n = ::write(STDERR_FILENO, bytes.data() + offset,
                                  bytes.size() - offset);
        if (n > 0) {
            offset += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
}

void forwardFilteredStderr(int fd) {
    if (::lseek(fd, 0, SEEK_SET) < 0) return;
    char buffer[4096];
    std::string pending;
    for (;;) {
        const ssize_t n = ::read(fd, buffer, sizeof(buffer));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        pending.append(buffer, static_cast<size_t>(n));
        size_t start = 0;
        for (;;) {
            const size_t newline = pending.find('\n', start);
            if (newline == std::string::npos) break;
            const std::string_view line =
                std::string_view(pending).substr(start, newline - start + 1);
            if (!isLibdecorPluginNoise(line)) writeStderr(line);
            start = newline + 1;
        }
        if (start > 0) pending.erase(0, start);
    }
    if (!pending.empty() && !isLibdecorPluginNoise(pending)) {
        writeStderr(pending);
    }
}
#endif

}  // namespace

VideoDriverKind classifyVideoDriver(std::string_view driver) {
    if (driver.empty()) return VideoDriverKind::Unknown;
    if (equalsIgnoreCase(driver, "x11")) return VideoDriverKind::X11;
    if (equalsIgnoreCase(driver, "wayland")) return VideoDriverKind::Wayland;
    return VideoDriverKind::Other;
}

bool envFlagEnabled(std::string_view value) {
    return equalsIgnoreCase(value, "1") || equalsIgnoreCase(value, "true") ||
           equalsIgnoreCase(value, "yes") || equalsIgnoreCase(value, "on");
}

StartupDecision decideStartup(std::string_view sdlVideoDriver,
                              std::string_view waylandDisplay,
                              std::string_view xwaylandValue) {
    StartupDecision decision;
    decision.driver = classifyVideoDriver(sdlVideoDriver);
    decision.xwaylandRequested = envFlagEnabled(xwaylandValue);

    if (decision.driver == VideoDriverKind::Unknown &&
        decision.xwaylandRequested) {
        // applyPlatformStartupHints() requests x11 before wayland before
        // SDL_Init. Until SDL reports the driver actually selected, keep the
        // X11 capability report instead of prematurely downgrading it to the
        // Wayland one.
        decision.waylandSession = false;
        decision.guidance = StartupGuidance::XWaylandActive;
    } else {
        decision.waylandSession =
            decision.driver == VideoDriverKind::Wayland ||
            (decision.driver == VideoDriverKind::Unknown &&
             !waylandDisplay.empty());

        if (decision.driver == VideoDriverKind::X11 &&
            decision.xwaylandRequested) {
            decision.guidance = StartupGuidance::XWaylandActive;
        } else if (decision.driver == VideoDriverKind::Wayland) {
            decision.guidance = decision.xwaylandRequested
                                    ? StartupGuidance::XWaylandUnavailable
                                    : StartupGuidance::WaylandFallback;
        } else if (decision.driver == VideoDriverKind::Unknown &&
                   !waylandDisplay.empty()) {
            // SDL has not selected a driver yet; the Wayland hint is the
            // useful one (the fallback cannot be confirmed before SDL_Init).
            decision.guidance = StartupGuidance::WaylandFallback;
        }
    }
    return decision;
}

bool isX11Backend(const StartupDecision& decision) {
    return decision.driver == VideoDriverKind::X11 ||
           (decision.driver == VideoDriverKind::Unknown &&
            !decision.waylandSession);
}

bool backendSupportsAlwaysOnTop(const StartupDecision& decision) {
    return !decision.waylandSession;
}

bool primarySelectionSupported(bool macOS, VideoDriverKind driver,
                               bool waylandQueryOk,
                               bool waylandProtocolPresent) {
    if (macOS) return false;
    switch (driver) {
        case VideoDriverKind::X11:
            return true;
        case VideoDriverKind::Wayland:
            return waylandQueryOk && waylandProtocolPresent;
        case VideoDriverKind::Unknown:
        case VideoDriverKind::Other:
            return false;
    }
    return false;
}

std::string startupGuidanceMessage(const StartupDecision& decision) {
    switch (decision.guidance) {
        case StartupGuidance::WaylandFallback:
            return "wayland: wlr-layer-shell placement unavailable; hotkeys "
                   "use the GlobalShortcuts portal when available, otherwise "
                   "bind `popterm --toggle` in desktop settings; set "
                   "POPTERM_XWAYLAND=1 to force the XWayland fallback";
        case StartupGuidance::XWaylandUnavailable:
            return "wayland: POPTERM_XWAYLAND=1 was requested but XWayland is "
                   "unavailable, so SDL fell back to the wayland driver; "
                   "hotkeys use the GlobalShortcuts portal when available, "
                   "otherwise bind `popterm --toggle` in desktop settings";
        case StartupGuidance::XWaylandActive:
            return "x11: POPTERM_XWAYLAND=1 requested; SDL selected the x11 "
                   "(XWayland) driver, so native placement and XGrabKey "
                   "hotkeys are enabled; IME uses XIM";
        case StartupGuidance::None:
            break;
    }
    return {};
}

bool waylandActivationAvailable(bool waylandSession,
                                bool waylandClientCompiled,
                                bool protocolBound) {
    return waylandSession && waylandClientCompiled && protocolBound;
}

bool windowResizeAnimationSupported(std::string_view videoDriver) {
    const VideoDriverKind kind = classifyVideoDriver(videoDriver);
    return kind != VideoDriverKind::Wayland && kind != VideoDriverKind::X11;
}

bool waylandVulkanNeedsVsyncWorkaround(std::string_view videoDriver,
                                       std::string_view rendererName) {
    return classifyVideoDriver(videoDriver) == VideoDriverKind::Wayland &&
           equalsIgnoreCase(rendererName, "vulkan");
}

bool waylandActivationTargetReady(bool hasWlSurface, bool hasXdgSurface,
                                  bool hasXdgToplevel) {
    return hasWlSurface && hasXdgSurface && hasXdgToplevel;
}

bool applyPlatformAppIdentity() {
    if (SDL_SetAppMetadata(kAppName, POPTERM_VERSION, kAppId)) return true;
    logWarn("startup: SDL_SetAppMetadata failed: {}", SDL_GetError());
    return false;
}

void applyPlatformStartupHints() {
#if defined(__linux__)
    const char* const value = std::getenv("POPTERM_XWAYLAND");
    if (!envFlagEnabled(value ? value : "")) return;

    // Must be in place before SDL_Init. Override priority beats a value the
    // user may already have in SDL_VIDEO_DRIVER. SDL accepts a comma-separated
    // driver list and falls back left to right, so XWayland is preferred but
    // an unavailable XWayland does not make SDL_Init fail: SDL selects
    // wayland and createPlatform() reports XWaylandUnavailable from the real
    // driver.
    if (SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "x11,wayland",
                                SDL_HINT_OVERRIDE)) {
        logInfo("startup: POPTERM_XWAYLAND=1 -> requesting the x11 (XWayland) "
                "SDL video driver, falling back to wayland if unavailable");
    } else {
        logWarn("startup: POPTERM_XWAYLAND=1 could not set "
                "SDL_HINT_VIDEO_DRIVER; set SDL_VIDEO_DRIVER=x11,wayland "
                "manually");
    }
#else
    // No-op outside Linux: macOS always uses Cocoa and has no XWayland.
#endif
}

PlatformStartupScope::PlatformStartupScope() {
#if defined(__linux__)
    if (const char* original = std::getenv("LIBDECOR_PLUGIN_DIR");
        original != nullptr) {
        hadPluginDir_ = true;
        savedPluginDir_ = original;
    }
    // /dev/null is always a non-directory: libdecor's opendir() fails and no
    // plugin is loaded. The original value (or its absence) is restored in
    // the destructor as soon as SDL_Init has finished plugin discovery.
    if (::setenv("LIBDECOR_PLUGIN_DIR", "/dev/null", 1) != 0) return;
    applied_ = true;

    savedStderr_ = ::fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 3);
    if (savedStderr_ < 0) return;
    captureFd_ = ::memfd_create("popterm-sdl-init-stderr", MFD_CLOEXEC);
    if (captureFd_ < 0) {
        ::close(savedStderr_);
        savedStderr_ = -1;
        return;
    }
    if (::dup2(captureFd_, STDERR_FILENO) < 0) {
        ::close(captureFd_);
        captureFd_ = -1;
        ::close(savedStderr_);
        savedStderr_ = -1;
    }
#endif
}

PlatformStartupScope::~PlatformStartupScope() {
#if defined(__linux__)
    if (savedStderr_ >= 0) {
        // Push anything already buffered in stderr into the capture before
        // restoring the original descriptor.
        (void)std::fflush(stderr);
        if (::dup2(savedStderr_, STDERR_FILENO) >= 0 && captureFd_ >= 0) {
            forwardFilteredStderr(captureFd_);
        }
        ::close(savedStderr_);
        savedStderr_ = -1;
    }
    if (captureFd_ >= 0) {
        ::close(captureFd_);
        captureFd_ = -1;
    }
    if (applied_) {
        if (hadPluginDir_) {
            (void)::setenv("LIBDECOR_PLUGIN_DIR", savedPluginDir_.c_str(), 1);
        } else {
            (void)::unsetenv("LIBDECOR_PLUGIN_DIR");
        }
    }
#endif
}

}  // namespace pt
