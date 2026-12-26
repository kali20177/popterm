#pragma once

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/Result.h"
#include "core/Types.h"
#include "core/WindowSpec.h"
#include "render/FontSpec.h"

namespace pt {

// On-disk config schema version. Bump it when a key is renamed or deprecated,
// and add the matching step to migrateConfig(). A key is never repurposed: a
// new meaning always gets a new name.
inline constexpr int kConfigVersion = 1;

enum class BellMode { Visual, Audible, Off };

// Extra deprecation metadata for Config::load. Production deprecations live on
// the schema row (ConfigKey::deprecatedSince); this list lets tests exercise
// the warning path while no production key is deprecated, and lets a caller
// annotate a key without editing the shared table.
struct ConfigDeprecation {
    std::string_view section;
    std::string_view key;
    int since = 0;             // config version that deprecated the key
    std::string_view message;  // optional extra context; "{name}" expands
};

// Successful load output: the config plus the warnings the loader collected.
// Defined after Config (it holds one by value); the forward declaration keeps
// the static load() declarations inside Config readable.
struct ConfigLoadResult;

struct Config {
    // Schema version this Config is written with. A file without the key is
    // treated as version 0 (pre-versioning) and migrated on load; a malformed
    // value is warned about and treated as current; a file from a newer build
    // is loaded best-effort with a warning.
    int configVersion = kConfigVersion;

    WindowSpec window{};
    FontSpec font{};
    UiFontSpec uiFont{};
    Theme theme{};

    // UI language: "auto" (follow the OS), "zh" or "en".
    std::string language = "auto";

    // Theme base. `themeName` is the preset backing the current colours (kept
    // when colours are customised so the 16-colour palette survives reloads);
    // it is always stored as the canonical preset slug, because load() resolves
    // aliases and display names. `themeFile` optionally loads a whole scheme
    // from an external file. Both are applied before explicit [theme]/[colors.*]
    // values, which override.
    // A successfully loaded file clears `themeName` and is the only way
    // `themeFile` becomes non-empty; a failed file leaves it empty.
    std::string themeName = "catppuccin-mocha";
    std::string themeFile;

    // Global show/hide hotkey. Linux uses ctrl+alt+grave because GNOME 50
    // already binds Super+grave (switch-group); macOS keeps Cmd+grave. The
    // example config uses the same Linux chord on both platforms.
#if defined(__APPLE__)
    std::string hotkey = "super+grave";
#else
    std::string hotkey = "ctrl+alt+grave";
#endif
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

    // Right-edge marker rail for OSC 133 shell-integration command
    // boundaries: a fixed-pitch command ladder beside the scrollbar. Single
    // switch by design: width, pitch, hit zone and colours are hardcoded or
    // theme-derived, not configurable.
    bool railShow = true;

    // Default cursor; DECSCUSR from the running application overrides it.
    int cursorShape = 1;  // 1 = block, 2 = underline, 3 = bar
    bool cursorBlink = true;
    // Visual: transient in-app attention border while the app is unfocused
    // (plus a best-effort platform flash). Audible: system beep where a path
    // exists; without one it warns once and falls back to the visible border.
    BellMode bell = BellMode::Visual;

    // OSC 52 clipboard access. Write is the default: remote programs can put
    // text on the clipboard, but reading it stays opt-in.
    Osc52Mode osc52 = Osc52Mode::Write;

    // Copy a mouse selection as soon as the button is released. The explicit
    // copy binding and the selection highlight are unaffected.
    bool copyOnSelect = false;

    // Desktop notifications for OSC 9 / OSC 777 while the app is unfocused.
    // The engine always parses the sequences; this only decides whether the
    // platform sees them. A failed send or missing backend falls back to the
    // in-app attention border and a best-effort platform flash.
    bool notifications = true;

    // [update] automatic check switch and optional manifest URL override.
    // An empty URL uses the built-in GitHub Release update.json address.
    bool updateCheck = true;
    std::string updateUrl;

    // [input] keyboard semantics. On macOS, true makes Option a Meta key (ESC
    // prefixes) instead of a character-composing key. Parsed, validated and
    // diffed on every platform so one config file stays portable; the
    // terminal engine only consults it on macOS.
    bool macOptionAsMeta = false;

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
    std::string keySearch = "super+f";
    // Cmd+K matches Terminal.app: clear the local scrollback and ask the
    // shell to redraw the screen.
    std::string keyClearScreen = "super+k";
    // Window management follows the macOS defaults: Cmd+M minimize, Cmd+H
    // hide, Cmd+Q quit. Zoom has no system-wide chord (the standard gesture
    // is the title-bar double-click), so popterm uses Cmd+Ctrl+M.
    std::string keyToggleZoom = "super+ctrl+m";
    std::string keyMinimizeWindow = "super+m";
    std::string keyHideWindow = "super+h";
    std::string keyQuitApp = "super+q";
#else
    std::string keyCopy = "ctrl+shift+c";
    std::string keyPaste = "ctrl+shift+v";
    std::string keySettings = "ctrl+comma";
    std::string keyNewTab = "ctrl+shift+t";
    std::string keyCloseTab = "ctrl+shift+w";
    std::string keySearch = "ctrl+shift+f";
    // Same action as macOS Cmd+K; Ctrl+L stays with the shell.
    std::string keyClearScreen = "ctrl+shift+k";
    // Classic WM conventions: Alt+F9 minimize, but GNOME 50 already binds
    // Alt+F10 to toggle-maximized, so zoom uses Ctrl+Alt+F10 to avoid fighting
    // the desktop shortcut. Linux has no app-hide convention, so hide stays
    // unbound. Ctrl+Shift+Q is the common "quit" chord (Ctrl+Q would take XON
    // from the terminal).
    std::string keyToggleZoom = "ctrl+alt+f10";
    std::string keyMinimizeWindow = "alt+f9";
    std::string keyHideWindow;
    std::string keyQuitApp = "ctrl+shift+q";
#endif
    std::string keyNextTab = "ctrl+tab";
    std::string keyPrevTab = "ctrl+shift+tab";

    // Font zoom. The bindings are ordinary [keys] rows, but the size they
    // change lives only for this process: it is never written back to the
    // config. macOS follows the terminal convention (Cmd+=/Cmd+-/Cmd+0);
    // Linux keeps Ctrl+Shift so the plain Ctrl chords stay with the shell.
#if defined(__APPLE__)
    std::string keyFontZoomIn = "super+equal";
    std::string keyFontZoomOut = "super+minus";
    std::string keyFontZoomReset = "super+0";
#else
    std::string keyFontZoomIn = "ctrl+shift+equal";
    std::string keyFontZoomOut = "ctrl+shift+minus";
    std::string keyFontZoomReset = "ctrl+shift+0";
#endif

    // Pane split/focus/resize bindings. Split and resize defaults follow
    // Windows Terminal; SDL3 key events report the unshifted keycode, so WT's
    // Alt+Shift++ is spelled `alt+shift+equal` here. Focus differs by
    // platform: macOS keeps Option+arrows for the shell's word motion and uses
    // Cmd+Option, while Linux keeps Alt+arrows.
    std::string keySplitVertical = "alt+shift+equal";
    std::string keySplitHorizontal = "alt+shift+minus";
#if defined(__APPLE__)
    std::string keyFocusPaneLeft = "super+alt+left";
    std::string keyFocusPaneRight = "super+alt+right";
    std::string keyFocusPaneUp = "super+alt+up";
    std::string keyFocusPaneDown = "super+alt+down";
#else
    std::string keyFocusPaneLeft = "alt+left";
    std::string keyFocusPaneRight = "alt+right";
    std::string keyFocusPaneUp = "alt+up";
    std::string keyFocusPaneDown = "alt+down";
#endif
    std::string keyResizePaneLeft = "alt+shift+left";
    std::string keyResizePaneRight = "alt+shift+right";
    std::string keyResizePaneUp = "alt+shift+up";
    std::string keyResizePaneDown = "alt+shift+down";
    // Zoom the focused pane over the whole content area, and back. The state
    // is per tab and lives only for this process.
    std::string keyTogglePaneZoom = "alt+shift+z";

    // Filled by load().
    std::string path;

    // ~/.config/popterm/config.toml (Linux) or
    // ~/Library/Application Support/popterm/config.toml (macOS).
    static std::string defaultPath();

    // Missing file is not an error: returns defaults with empty warnings.
    // Invalid entries and compatibility warnings (deprecated keys, a file
    // version newer than kConfigVersion) are collected in `warnings`
    // (line-prefixed, joined with "; ", maybe several) and skipped; every valid
    // entry still applies. A bad value is never applied partially.
    //
    // The only failure is an I/O failure on a path that exists but cannot be
    // read (a directory, permission denied): the caller still starts with
    // defaults, it just gets a message to log.
    //
    // A file whose version is older than kConfigVersion (or that has no
    // version at all) is backed up to `<path>.bak` and then migrated; after a
    // successful migration the new version is patched back into the file
    // (comments and unknown keys preserved) so the next load does not migrate
    // again. Neither a failed backup nor a failed migration/patch is fatal.
    // A config_version that is present but malformed keeps its parse warning
    // and is treated as current, so a typo never overwrites a good backup.
    static Result<ConfigLoadResult> load(const std::string& path);

    // Same as load(), plus deprecation entries for keys that have no metadata
    // on their schema row. Matching keys still load; the loader records one
    // warning per key per load.
    static Result<ConfigLoadResult> load(
        const std::string& path,
        std::span<const ConfigDeprecation> extraDeprecated);

    // Same parsing and in-memory migration as load(), but never writes a
    // backup or patches the file. Used by short-lived read-only CLI commands
    // such as `popterm --check-update`.
    static Result<ConfigLoadResult> loadReadOnly(const std::string& path);

    // Rewrites only the given "section.key" entries in an existing TOML file,
    // preserving comments (including inline comments), ordering, line endings
    // and unknown keys. Missing keys/sections are appended; values must already
    // be TOML-rendered. Used by the settings panel and --import-theme.
    static Result<void> patchFile(
        const std::string& path,
        const std::vector<std::pair<std::string, std::string>>& updates);

    // "section.key" -> TOML-rendered value for every supported key that
    // differs from `base`. Feed this to patchFile().
    std::vector<std::pair<std::string, std::string>> diff(
        const Config& base) const;
};

// A successful load: `warnings` is the same "; "-joined, line-prefixed text
// the old `std::string* err` out-param carried (empty when the file was clean
// or absent). Keeping it next to the Config makes "loaded with warnings" a
// value instead of a side channel.
struct ConfigLoadResult {
    Config config;
    std::string warnings;
};

// Runs the version chain from `from` to `to` and stamps the result with the
// target version. Both bounds are clamped to [0, kConfigVersion], so a target
// newer than this binary is not stamped with an unknown version. A backwards
// request (from > to after clamping) fails: there is no downgrade step, and
// stamping an older version would make the next load migrate again. A step
// may rename or deprecate a key but must never change what an existing key
// means; old spellings keep loading (marked deprecated in the schema) so old
// files stay interpretable. Every step must be idempotent: running the same
// migration twice yields the same Config.
Result<Config> migrateConfig(Config cfg, int from, int to);

// Resolves a path-valued setting the way load() resolves [theme] file: a
// leading "~" ("~" or "~user") is expanded, and a still-relative path is
// taken relative to `configPath`'s directory when that is non-empty. The
// settings panel uses this to validate the exact file load() would open.
std::string resolveConfigRelativePath(const std::string& path,
                                      const std::string& configPath);

}  // namespace pt
