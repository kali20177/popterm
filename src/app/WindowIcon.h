// Best-effort window icon loading for the main and settings toplevels.
//
// The PNG asset is optional at runtime: a custom install may not ship it and a
// Wayland compositor may lack xdg_toplevel_icon_v1 (GNOME 50 does). Every
// failure returns false and logs at most once per process so the terminal
// keeps working without an icon.
#pragma once

#include <string>
#include <string_view>
#include <vector>

struct SDL_Window;

namespace pt {

// Candidate PNG paths in priority order: explicit override, next to the
// executable (build tree), the installed prefix's hicolor directory, then the
// XDG data directories. `exeDir` is SDL_GetBasePath() (usually ending in a
// separator); `xdgDataHome` and `xdgDataDirs` are the XDG environment values.
// Pure so tests can check path resolution without loading SDL.
std::vector<std::string> windowIconCandidates(std::string_view exeDir,
                                              std::string_view xdgDataHome,
                                              std::string_view xdgDataDirs,
                                              std::string_view overridePath = {});

// First existing regular file among windowIconCandidates(), or an empty string
// when the asset is absent.
std::string findWindowIconPath(std::string_view exeDir,
                               std::string_view xdgDataHome,
                               std::string_view xdgDataDirs,
                               std::string_view overridePath = {});

// Environment-driven lookup used at runtime (SDL_GetBasePath plus XDG_DATA_HOME
// / XDG_DATA_DIRS with their standard defaults).
std::string findWindowIconPath();

// Loads the PNG at `path` and sets it on `window`. Returns false without
// throwing or crashing when the file is missing/unreadable or SDL's backend
// cannot set a window icon; repeated failures log only once per process.
bool applyWindowIcon(SDL_Window* window, const std::string& path);

// Discovers the icon and applies it to `window`.
bool applyWindowIcon(SDL_Window* window);

}  // namespace pt
