#pragma once

#include <string>
#include <utility>
#include <vector>

#include "app/WindowController.h"
#include "core/Types.h"
#include "render/Renderer.h"

namespace pt {

enum class BellMode { Visual, Audible, Off };

struct Config {
    WindowSpec window{};
    FontSpec font{};
    Theme theme{};

    std::string hotkey = "super+grave";
    bool hideOnFocusLoss = false;
    int hideDelayMs = 0;  // 0 = hide as soon as focus is lost
    bool prewarm = true;
    // Exit the whole app (not just hide the popup) when the shell exits.
    bool quitOnShellExit = false;
    std::string shell;
    int scrollbackBytes = 8 * 1024 * 1024;
    int paddingPx = 8;

    // Default cursor; DECSCUSR from the running application overrides it.
    int cursorShape = 1;  // 1 = block, 2 = underline, 3 = bar
    bool cursorBlink = true;
    BellMode bell = BellMode::Visual;

    // [keys] bindings, parsed with the core/Hotkey.h syntax. An empty string
    // disables that binding.
    std::string keyScrollUp = "ctrl+shift+up";
    std::string keyScrollDown = "ctrl+shift+down";
    std::string keyPageUp = "shift+pageup";
    std::string keyPageDown = "shift+pagedown";
    std::string keyScrollTop = "ctrl+shift+home";
    std::string keyScrollBottom = "ctrl+shift+end";
#if defined(__APPLE__)
    std::string keyCopy = "super+c";
    std::string keyPaste = "super+v";
    std::string keySettings = "super+comma";
#else
    std::string keyCopy = "ctrl+shift+c";
    std::string keyPaste = "ctrl+shift+v";
    std::string keySettings = "ctrl+comma";
#endif

    // Filled by load().
    std::string path;

    // ~/.config/popterm/config.toml (Linux) or
    // ~/Library/Application Support/popterm/config.toml (macOS).
    static std::string defaultPath();

    // Missing file is not an error: returns defaults and leaves err empty.
    // Parse errors are reported in err and defaults are kept.
    static Config load(const std::string& path, std::string* err);

    // Rewrites only the given "section.key" entries in an existing TOML file,
    // preserving comments, ordering and unknown keys. Missing keys/sections
    // are appended; values must already be TOML-rendered. Used by the
    // settings panel.
    static bool patchFile(
        const std::string& path,
        const std::vector<std::pair<std::string, std::string>>& updates,
        std::string* err);

    // "section.key" -> TOML-rendered value for every supported key that
    // differs from `base`. Feed this to patchFile().
    std::vector<std::pair<std::string, std::string>> diff(
        const Config& base) const;
};

}  // namespace pt
