#include "app/WindowIcon.h"

#include <SDL3/SDL.h>

#include <cstdlib>
#include <filesystem>
#include <system_error>

#include "core/Log.h"

namespace pt {
namespace {

constexpr char kIconFileName[] = "popterm.png";
constexpr char kIconRelativePath[] =
    "share/icons/hicolor/256x256/apps/popterm.png";

std::string joinPath(std::string_view dir, std::string_view rel) {
    if (dir.empty()) return std::string(rel);
    std::string out(dir);
    if (out.back() != '/' && out.back() != '\\') out.push_back('/');
    out.append(rel);
    return out;
}

std::string parentPrefixIconPath(std::string_view exeDir) {
    // Installed layout: <prefix>/bin/popterm -> <prefix>/share/icons/...
    return joinPath(exeDir, std::string("../") + kIconRelativePath);
}

}  // namespace

std::vector<std::string> windowIconCandidates(std::string_view exeDir,
                                              std::string_view xdgDataHome,
                                              std::string_view xdgDataDirs,
                                              std::string_view overridePath) {
    std::vector<std::string> out;
    if (!overridePath.empty()) out.emplace_back(overridePath);
    if (!exeDir.empty()) {
        // Build tree: the asset is copied next to the executable.
        out.push_back(joinPath(exeDir, kIconFileName));
        out.push_back(parentPrefixIconPath(exeDir));
    }
    if (!xdgDataHome.empty()) {
        out.push_back(joinPath(xdgDataHome,
                               std::string("icons/hicolor/256x256/apps/") +
                                   kIconFileName));
    }
    std::size_t start = 0;
    while (start <= xdgDataDirs.size()) {
        const std::size_t end = xdgDataDirs.find(':', start);
        const std::string_view dir =
            xdgDataDirs.substr(start, end == std::string_view::npos
                                          ? std::string_view::npos
                                          : end - start);
        if (!dir.empty()) {
            out.push_back(joinPath(
                dir, std::string("icons/hicolor/256x256/apps/") +
                         kIconFileName));
        }
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return out;
}

std::string findWindowIconPath(std::string_view exeDir,
                               std::string_view xdgDataHome,
                               std::string_view xdgDataDirs,
                               std::string_view overridePath) {
    for (const std::string& candidate :
         windowIconCandidates(exeDir, xdgDataHome, xdgDataDirs, overridePath)) {
        if (candidate.empty()) continue;
        std::error_code ec;
        if (std::filesystem::is_regular_file(candidate, ec)) return candidate;
    }
    return {};
}

std::string findWindowIconPath() {
    const char* base = SDL_GetBasePath();
    const std::string exeDir = base != nullptr ? base : "";

    const char* xdgHome = std::getenv("XDG_DATA_HOME");
    const char* home = std::getenv("HOME");
    std::string dataHome;
    if (xdgHome != nullptr && *xdgHome != '\0') {
        dataHome = xdgHome;
    } else if (home != nullptr && *home != '\0') {
        dataHome = joinPath(home, ".local/share");
    }

    const char* xdgDirs = std::getenv("XDG_DATA_DIRS");
    const std::string dataDirs =
        (xdgDirs != nullptr && *xdgDirs != '\0')
            ? std::string(xdgDirs)
            : std::string("/usr/local/share:/usr/share");
    return findWindowIconPath(exeDir, dataHome, dataDirs);
}

bool applyWindowIcon(SDL_Window* window, const std::string& path) {
    if (!window || path.empty()) return false;
    SDL_Surface* icon = SDL_LoadPNG(path.c_str());
    if (!icon) {
        static bool loggedLoad = false;
        if (!loggedLoad) {
            loggedLoad = true;
            logInfo("window icon: cannot load {} ({}); continuing without icon",
                    path, SDL_GetError());
        }
        return false;
    }
    const bool applied = SDL_SetWindowIcon(window, icon);
    std::string error;
    if (!applied) error = SDL_GetError();
    SDL_DestroySurface(icon);
    if (!applied) {
        static bool loggedSet = false;
        if (!loggedSet) {
            loggedSet = true;
            logInfo("window icon: backend cannot set a window icon ({}); "
                    "continuing without icon",
                    error);
        }
        return false;
    }
    return true;
}

bool applyWindowIcon(SDL_Window* window) {
    if (!window) return false;
    const std::string path = findWindowIconPath();
    if (path.empty()) {
        static bool loggedMissing = false;
        if (!loggedMissing) {
            loggedMissing = true;
            logInfo("window icon: {} not found next to the executable or in "
                    "the XDG icon directories; continuing without icon",
                    kIconFileName);
        }
        return false;
    }
    return applyWindowIcon(window, path);
}

}  // namespace pt
