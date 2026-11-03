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

    // UI language: "auto" (follow the OS), "zh" or "en".
    std::string language = "auto";

    // Theme base. `themeName` is the preset backing the current colours (kept
    // when colours are customised so the 16-colour palette survives reloads);
    // `themeFile` optionally loads a whole scheme from an external file. Both
    // are applied before explicit [theme]/[colors.*] values, which override.
    // A successfully loaded file clears `themeName` and is the only way
    // `themeFile` becomes non-empty; a failed file leaves it empty.
    std::string themeName = "catppuccin-mocha";
    std::string themeFile;

    std::string hotkey = "super+grave";
    bool hideOnFocusLoss = false;
    int hideDelayMs = 0;  // 0 = hide as soon as focus is lost
    bool prewarm = true;
    // Exit the whole app (not just hide the popup) when the shell exits.
    bool quitOnShellExit = false;
    std::string shell;
    int scrollbackBytes = 8 * 1024 * 1024;
    int paddingPx = 8;

    // Thin tab strip above the grid. Its right edge carries the gear icon that
    // opens the settings panel.
    bool showTabBar = true;
    int tabBarHeightPx = 0;  // 0 = derived from the font's cell height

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
    std::string keyNewTab = "super+t";
    std::string keyCloseTab = "super+w";
#else
    std::string keyCopy = "ctrl+shift+c";
    std::string keyPaste = "ctrl+shift+v";
    std::string keySettings = "ctrl+comma";
    std::string keyNewTab = "ctrl+shift+t";
    std::string keyCloseTab = "ctrl+shift+w";
#endif
    std::string keyNextTab = "ctrl+tab";
    std::string keyPrevTab = "ctrl+shift+tab";

    // Filled by load().
    std::string path;

    // ~/.config/popterm/config.toml (Linux) or
    // ~/Library/Application Support/popterm/config.toml (macOS).
    static std::string defaultPath();

    // Missing file is not an error: returns defaults and leaves err empty.
    // Invalid entries are recorded in err (line-prefixed, maybe several) and
    // skipped; every valid entry still applies. A bad value is never applied
    // partially.
    static Config load(const std::string& path, std::string* err);

    // Rewrites only the given "section.key" entries in an existing TOML file,
    // preserving comments (including inline comments), ordering, line endings
    // and unknown keys. Missing keys/sections are appended; values must already
    // be TOML-rendered. Used by the settings panel and --import-theme.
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
