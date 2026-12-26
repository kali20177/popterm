// Config diff + in-place patching used by the settings UI.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "app/Config.h"
#include "core/Hotkey.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, \
                         __LINE__, #cond);                              \
            ++gFailures;                                                \
        }                                                               \
    } while (0)

std::string valueOf(
    const std::vector<std::pair<std::string, std::string>>& updates,
    const std::string& key) {
    for (const auto& [k, v] : updates) {
        if (k == key) return v;
    }
    return "<missing>";
}

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

std::string readAll(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

void writeAll(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

int countChar(const std::string& text, char needle) {
    int count = 0;
    for (char c : text) {
        if (c == needle) ++count;
    }
    return count;
}

bool hasLoneLf(const std::string& text) {
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r')) return true;
    }
    return false;
}

int countSubstr(const std::string& haystack, const std::string& needle) {
    int count = 0;
    for (size_t pos = haystack.find(needle); pos != std::string::npos;
         pos = haystack.find(needle, pos + needle.size())) {
        ++count;
    }
    return count;
}

// A fresh, empty directory under the system temp dir. Removed by the caller.
std::string makeTempDir(const std::string& name) {
    std::error_code ec;
    const std::string dir =
        (std::filesystem::temp_directory_path(ec) / name).string();
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

bool exists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

// Config::load returns Result<ConfigLoadResult>; the tests below care about
// the Config and the warnings, so this keeps every assertion readable and
// turns an unexpected load failure into a test failure instead of a crash.
Config loadConfig(const std::string& path, std::string* warnings = nullptr) {
    auto loaded = Config::load(path);
    if (!loaded) {
        std::fprintf(stderr, "Config::load(%s) failed: %s\n", path.c_str(),
                     loaded.error().message.c_str());
        ++gFailures;
        return Config{};
    }
    if (warnings) *warnings = loaded->warnings;
    return std::move(loaded->config);
}

Config loadConfig(const std::string& path,
                  std::span<const ConfigDeprecation> extraDeprecated,
                  std::string* warnings) {
    auto loaded = Config::load(path, extraDeprecated);
    if (!loaded) {
        std::fprintf(stderr, "Config::load(%s) failed: %s\n", path.c_str(),
                     loaded.error().message.c_str());
        ++gFailures;
        return Config{};
    }
    if (warnings) *warnings = loaded->warnings;
    return std::move(loaded->config);
}

Config migrateOrFail(Config cfg, int from, int to) {
    auto migrated = migrateConfig(std::move(cfg), from, to);
    if (!migrated) {
        std::fprintf(stderr, "migrateConfig(%d, %d) failed: %s\n", from, to,
                     migrated.error().message.c_str());
        ++gFailures;
        return Config{};
    }
    return std::move(*migrated);
}

void testDiff() {
    Config base;
    base.theme = makeDefaultTheme();
    CHECK(base.diff(base).empty());

    Config changed = base;
    changed.font.px = 18;
    changed.window.placement = PlacementMode::SlideFromLeft;
    changed.cursorBlink = false;
    changed.theme.defaultBg = Color::rgb(0x01, 0x02, 0x03);
    changed.keyCopy = "";
    changed.font.lineHeight = 1.2f;

    const auto diff = changed.diff(base);
    CHECK(diff.size() == 6);
    CHECK(valueOf(diff, "font.size") == "18");
    CHECK(valueOf(diff, "window.placement") == "\"left\"");
    CHECK(valueOf(diff, "term.cursor_blink") == "false");
    CHECK(valueOf(diff, "theme.background") == "\"#010203\"");
    CHECK(valueOf(diff, "keys.copy") == "\"\"");
    CHECK(valueOf(diff, "font.line_height") == "1.2");
}

void testPatchFile() {
    const std::string path = "/tmp/popterm-config-patch-test.toml";
    std::remove(path.c_str());
    {
        std::ofstream out(path);
        out << "# header comment\n"
            << "[font]\n"
            << "size = 14\n"
            << "# keep this comment\n"
            << "unknown_key = \"xyz\"\n"
            << "\n"
            << "[keys]\n"
            << "hotkey = \"ctrl+alt+grave\"\n";
    }

    auto patched = Config::patchFile(
        path,
        {{"font.size", "18"},
         {"font.line_height", "1.2"},
         {"keys.copy", "\"super+c\""},
         {"term.bell", "\"off\""}});
    const bool ok = patched.has_value();
    CHECK(ok);
    if (!ok) {
        std::fprintf(stderr, "patchFile: %s\n",
                     patched.error().message.c_str());
        std::remove(path.c_str());
        return;
    }

    const std::string text = readAll(path);
    CHECK(contains(text, "# header comment"));
    CHECK(contains(text, "# keep this comment"));
    CHECK(contains(text, "unknown_key = \"xyz\""));
    CHECK(contains(text, "size = 18"));
    CHECK(contains(text, "line_height = 1.2"));
    CHECK(contains(text, "copy = \"super+c\""));
    CHECK(contains(text, "[term]"));
    CHECK(contains(text, "bell = \"off\""));
    CHECK(!contains(text, "size = 14"));

    std::string loadErr;
    const Config loaded = loadConfig(path);
    CHECK(loadErr.empty());
    CHECK(loaded.font.px == 18);
    CHECK(loaded.font.lineHeight > 1.19f && loaded.font.lineHeight < 1.21f);
    CHECK(loaded.keyCopy == "super+c");
    CHECK(loaded.bell == BellMode::Off);
    CHECK(loaded.keyScrollUp == "ctrl+shift+up");  // untouched default

    std::remove(path.c_str());
}

// [ui_font] is independent of the terminal [font] section: loading, diff and
// patch must not cross-write either section.
void testUiFontConfig() {
    const std::string path = "/tmp/popterm-config-ui-font-test.toml";
    std::remove(path.c_str());
    writeAll(path,
             "[font]\n"
             "path = \"/tmp/terminal.ttf\"\n"
             "size = 14\n"
             "\n"
             "[ui_font]\n"
             "path = \"/tmp/ui.ttf\"\n"
             "size = 20\n");

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.font.path == "/tmp/terminal.ttf");
    CHECK(cfg.font.px == 14);
    CHECK(cfg.uiFont.path == "/tmp/ui.ttf");
    CHECK(cfg.uiFont.px == 20);

    Config changed = cfg;
    changed.uiFont.px = 22;
    const auto updates = changed.diff(cfg);
    CHECK(updates.size() == 1);
    CHECK(valueOf(updates, "ui_font.size") == "22");
    CHECK(valueOf(updates, "font.size") == "<missing>");

    auto patched = Config::patchFile(path, updates);
    CHECK(patched.has_value());
    if (patched) {
        const std::string text = readAll(path);
        CHECK(contains(text, "[ui_font]"));
        CHECK(contains(text, "size = 22"));
        const Config reloaded = loadConfig(path, &err);
        CHECK(err.empty());
        CHECK(reloaded.uiFont.px == 22);
        CHECK(reloaded.font.px == 14);
        CHECK(reloaded.font.path == "/tmp/terminal.ttf");
    }
    std::remove(path.c_str());
}

void testTabsConfig() {
    const std::string path = "/tmp/popterm-config-tabs-test.toml";
    std::remove(path.c_str());
    {
        std::ofstream out(path);
        out << "[tabs]\n"
            << "show = false\n"
            << "height = 36\n"
            << "\n"
            << "[keys]\n"
            << "new_tab = \"f13\"\n"
            << "close_tab = \"\"\n"
            << "next_tab = \"ctrl+tab\"\n";
    }

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(!cfg.showTabBar);
    CHECK(cfg.tabBarHeightPx == 36);
    CHECK(cfg.keyNewTab == "f13");
    CHECK(cfg.keyCloseTab.empty());
    CHECK(cfg.keyNextTab == "ctrl+tab");
    CHECK(cfg.keyPrevTab == "ctrl+shift+tab");  // untouched default

    const Config base;
    const auto diff = cfg.diff(base);
    CHECK(valueOf(diff, "tabs.show") == "false");
    CHECK(valueOf(diff, "tabs.height") == "36");
    CHECK(valueOf(diff, "keys.new_tab") == "\"f13\"");
    CHECK(valueOf(diff, "keys.close_tab") == "\"\"");

    std::remove(path.c_str());
}

// [term] osc52 defaults to write and round-trips through diff/patch/load; an
// unknown spelling warns and keeps the default instead of rejecting the file.
void testOsc52Config() {
    Config defaults;
    defaults.theme = makeDefaultTheme();
    CHECK(defaults.osc52 == Osc52Mode::Write);

    const std::string path = "/tmp/popterm-config-osc52-test.toml";
    std::remove(path.c_str());
    writeAll(path, "[term]\nosc52 = \"read-write\"\n");

    const Config cfg = loadConfig(path);
    CHECK(cfg.osc52 == Osc52Mode::ReadWrite);

    const auto diff = cfg.diff(defaults);
    CHECK(valueOf(diff, "term.osc52") == "\"read-write\"");
    CHECK(diff.size() == 1);
    CHECK(Config::patchFile(path, diff));

    const Config reloaded = loadConfig(path);
    CHECK(reloaded.osc52 == Osc52Mode::ReadWrite);

    writeAll(path, "[term]\nosc52 = \"sometimes\"\n");
    std::string warnings;
    const Config bad = loadConfig(path, &warnings);
    CHECK(!warnings.empty());
    CHECK(bad.osc52 == Osc52Mode::Write);
    CHECK(bad.diff(defaults).empty());

    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// [term] copy_on_select defaults to false and round-trips through
// diff/patch/load; an unknown spelling warns and keeps the default.
void testCopyOnSelectConfig() {
    Config defaults;
    defaults.theme = makeDefaultTheme();
    CHECK(!defaults.copyOnSelect);

    const std::string path = "/tmp/popterm-config-copy-on-select-test.toml";
    std::remove(path.c_str());
    writeAll(path, "[term]\ncopy_on_select = true\n");

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.copyOnSelect);

    const auto diff = cfg.diff(defaults);
    CHECK(valueOf(diff, "term.copy_on_select") == "true");
    CHECK(diff.size() == 1);
    CHECK(Config::patchFile(path, diff));

    const Config reloaded = loadConfig(path);
    CHECK(reloaded.copyOnSelect);

    writeAll(path, "[term]\ncopy_on_select = \"sometimes\"\n");
    std::string warnings;
    const Config bad = loadConfig(path, &warnings);
    CHECK(!warnings.empty());
    CHECK(!bad.copyOnSelect);
    CHECK(bad.diff(defaults).empty());

    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// [term] notifications defaults to true (old configs keep the new behaviour
// without an entry) and round-trips through diff/patch/load. An unknown
// spelling warns and keeps the default.
void testNotificationsConfig() {
    Config defaults;
    defaults.theme = makeDefaultTheme();
    CHECK(defaults.notifications);

    const std::string path = "/tmp/popterm-config-notifications-test.toml";
    std::remove(path.c_str());
    writeAll(path, "[term]\nnotifications = false\n");

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(!cfg.notifications);

    const auto diff = cfg.diff(defaults);
    CHECK(valueOf(diff, "term.notifications") == "false");
    CHECK(diff.size() == 1);
    CHECK(Config::patchFile(path, diff));

    const Config reloaded = loadConfig(path);
    CHECK(!reloaded.notifications);

    writeAll(path, "[term]\nnotifications = \"sometimes\"\n");
    std::string warnings;
    const Config bad = loadConfig(path, &warnings);
    CHECK(!warnings.empty());
    CHECK(bad.notifications);
    CHECK(bad.diff(defaults).empty());

    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

void testPaneConfig() {
    const std::string path = "/tmp/popterm-config-panes-test.toml";
    std::remove(path.c_str());
    {
        std::ofstream out(path);
        out << "[keys]\n"
            << "split_vertical = \"ctrl+alt+equal\"\n"
            << "split_horizontal = \"\"\n"
            << "focus_pane_left = \"f1\"\n"
            << "resize_pane_down = \"ctrl+alt+down\"\n";
    }

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.keySplitVertical == "ctrl+alt+equal");
    CHECK(cfg.keySplitHorizontal.empty());
    CHECK(cfg.keyFocusPaneLeft == "f1");
    CHECK(cfg.keyResizePaneDown == "ctrl+alt+down");
    // Untouched pane keys keep their platform defaults.
#if defined(__APPLE__)
    CHECK(cfg.keyFocusPaneRight == "super+alt+right");
#else
    CHECK(cfg.keyFocusPaneRight == "alt+right");
#endif
    CHECK(cfg.keyResizePaneLeft == "alt+shift+left");

    const Config base;
    const auto diff = cfg.diff(base);
    CHECK(valueOf(diff, "keys.split_vertical") == "\"ctrl+alt+equal\"");
    CHECK(valueOf(diff, "keys.split_horizontal") == "\"\"");
    CHECK(valueOf(diff, "keys.focus_pane_left") == "\"f1\"");
    CHECK(valueOf(diff, "keys.resize_pane_down") == "\"ctrl+alt+down\"");

    std::remove(path.c_str());
}

// Pane focus defaults are platform-specific: macOS reserves Option+arrows for
// the shell's word motion and focuses panes with Cmd+Option; Linux keeps
// Alt+arrows. Split and resize stay the same on both platforms.
void testPaneDefaultBindings() {
    const Config defaults;
#if defined(__APPLE__)
    CHECK(defaults.keyFocusPaneLeft == "super+alt+left");
    CHECK(defaults.keyFocusPaneRight == "super+alt+right");
    CHECK(defaults.keyFocusPaneUp == "super+alt+up");
    CHECK(defaults.keyFocusPaneDown == "super+alt+down");
#else
    CHECK(defaults.keyFocusPaneLeft == "alt+left");
    CHECK(defaults.keyFocusPaneRight == "alt+right");
    CHECK(defaults.keyFocusPaneUp == "alt+up");
    CHECK(defaults.keyFocusPaneDown == "alt+down");
#endif
    CHECK(defaults.keyResizePaneLeft == "alt+shift+left");
    CHECK(defaults.keyResizePaneRight == "alt+shift+right");
    CHECK(defaults.keyResizePaneUp == "alt+shift+up");
    CHECK(defaults.keyResizePaneDown == "alt+shift+down");
    CHECK(defaults.keySplitVertical == "alt+shift+equal");
    CHECK(defaults.keySplitHorizontal == "alt+shift+minus");
}

// [keys] clear_screen: platform default, load, and diff/patch round-trip.
// The chord itself is platform-dependent but the key loads everywhere.
void testClearScreenConfig() {
    const Config defaults;
#if defined(__APPLE__)
    CHECK(defaults.keyClearScreen == "super+k");
#else
    CHECK(defaults.keyClearScreen == "ctrl+shift+k");
#endif

    const std::string path = "/tmp/popterm-config-clear-screen.toml";
    writeAll(path, "[keys]\nclear_screen = \"ctrl+alt+k\"\n");
    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.keyClearScreen == "ctrl+alt+k");

    Config base;
    base.theme = makeDefaultTheme();
    const auto updates = cfg.diff(base);
    CHECK(valueOf(updates, "keys.clear_screen") == "\"ctrl+alt+k\"");

    // patchFile updates the chord in place; the reload reads it back.
    writeAll(path, "[keys]\nclear_screen = \"f12\"\n");
    CHECK(Config::patchFile(path, updates));
    std::string reloadErr;
    const Config reloaded = loadConfig(path, &reloadErr);
    CHECK(reloadErr.empty());
    CHECK(reloaded.keyClearScreen == "ctrl+alt+k");

    // "" disables the binding and round-trips as an empty value.
    writeAll(path, "[keys]\nclear_screen = \"\"\n");
    std::string emptyErr;
    const Config disabled = loadConfig(path, &emptyErr);
    CHECK(emptyErr.empty());
    CHECK(disabled.keyClearScreen.empty());
    const auto disableUpdates = disabled.diff(base);
    CHECK(valueOf(disableUpdates, "keys.clear_screen") == "\"\"");

    std::remove(path.c_str());
}

// [keys] font_zoom_*: platform defaults plus the usual load / diff / patch
// round-trip. The keys load on every platform; only the defaults differ.
void testFontZoomConfig() {
    const Config defaults;
#if defined(__APPLE__)
    CHECK(defaults.keyFontZoomIn == "super+equal");
    CHECK(defaults.keyFontZoomOut == "super+minus");
    CHECK(defaults.keyFontZoomReset == "super+0");
#else
    CHECK(defaults.keyFontZoomIn == "ctrl+shift+equal");
    CHECK(defaults.keyFontZoomOut == "ctrl+shift+minus");
    CHECK(defaults.keyFontZoomReset == "ctrl+shift+0");
#endif

    // A default that does not parse would leave loadBindings() falling back
    // with only a warning, so pin the chord syntax too.
    HotkeySpec zoomIn;
    HotkeySpec zoomOut;
    HotkeySpec zoomReset;
    CHECK(parseHotkey(defaults.keyFontZoomIn, &zoomIn, nullptr));
    CHECK(parseHotkey(defaults.keyFontZoomOut, &zoomOut, nullptr));
    CHECK(parseHotkey(defaults.keyFontZoomReset, &zoomReset, nullptr));
    CHECK(zoomIn.key != 0 && zoomOut.key != 0 && zoomReset.key != 0);

    const std::string path = "/tmp/popterm-config-font-zoom.toml";
    writeAll(path,
             "[keys]\n"
             "font_zoom_in = \"ctrl+alt+plus\"\n"
             "font_zoom_out = \"\"\n"
             "font_zoom_reset = \"f12\"\n");
    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.keyFontZoomIn == "ctrl+alt+plus");
    CHECK(cfg.keyFontZoomOut.empty());
    CHECK(cfg.keyFontZoomReset == "f12");

    Config base;
    base.theme = makeDefaultTheme();
    const auto updates = cfg.diff(base);
    CHECK(valueOf(updates, "keys.font_zoom_in") == "\"ctrl+alt+plus\"");
    CHECK(valueOf(updates, "keys.font_zoom_out") == "\"\"");
    CHECK(valueOf(updates, "keys.font_zoom_reset") == "\"f12\"");

    // patchFile rewrites the run-together section in place.
    writeAll(path, "[keys]\nfont_zoom_in = \"super+equal\"\n");
    CHECK(Config::patchFile(path, updates));
    std::string reloadErr;
    const Config reloaded = loadConfig(path, &reloadErr);
    CHECK(reloadErr.empty());
    CHECK(reloaded.keyFontZoomIn == "ctrl+alt+plus");
    CHECK(reloaded.keyFontZoomOut.empty());
    CHECK(reloaded.keyFontZoomReset == "f12");

    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// [keys] toggle_pane_zoom: one pane binding with the same default on both
// hosts. The zoom itself is session state; only the chord round-trips.
void testTogglePaneZoomConfig() {
    const Config defaults;
    CHECK(defaults.keyTogglePaneZoom == "alt+shift+z");

    // A default that does not parse would leave loadBindings() warning once
    // per launch and falling back, so pin the chord syntax.
    HotkeySpec zoom;
    CHECK(parseHotkey(defaults.keyTogglePaneZoom, &zoom, nullptr));
    CHECK(zoom.key != 0);

    const std::string path = "/tmp/popterm-config-pane-zoom.toml";
    writeAll(path, "[keys]\ntoggle_pane_zoom = \"ctrl+alt+z\"\n");
    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.keyTogglePaneZoom == "ctrl+alt+z");

    Config base;
    base.theme = makeDefaultTheme();
    const auto updates = cfg.diff(base);
    CHECK(valueOf(updates, "keys.toggle_pane_zoom") == "\"ctrl+alt+z\"");

    // patchFile rewrites the section in place; the reload reads it back.
    writeAll(path, "[keys]\ntoggle_pane_zoom = \"alt+shift+z\"\n");
    CHECK(Config::patchFile(path, updates));
    std::string reloadErr;
    const Config reloaded = loadConfig(path, &reloadErr);
    CHECK(reloadErr.empty());
    CHECK(reloaded.keyTogglePaneZoom == "ctrl+alt+z");

    // "" disables the binding and round-trips as an empty value.
    writeAll(path, "[keys]\ntoggle_pane_zoom = \"\"\n");
    std::string emptyErr;
    const Config disabled = loadConfig(path, &emptyErr);
    CHECK(emptyErr.empty());
    CHECK(disabled.keyTogglePaneZoom.empty());
    const auto disabledUpdates = disabled.diff(base);
    CHECK(valueOf(disabledUpdates, "keys.toggle_pane_zoom") == "\"\"");

    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// The pure zoom step rule lives in render/FontSpec.h. It is pinned here
// because popterm_config links no SDL and needs no font engine, so this runs
// on every host; the GUI reload path is not covered here.
void testFontZoomClamp() {
    CHECK(kFontZoomMinPx == 6);
    CHECK(kFontZoomMaxPx == 72);
    CHECK(kFontZoomStepPx == 1);

    // In range: one pixel per step in either direction.
    CHECK(nextFontZoomPx(14, kFontZoomStepPx) == 15);
    CHECK(nextFontZoomPx(14, -kFontZoomStepPx) == 13);

    // The bounds are inclusive, and a step outward leaves the size alone.
    CHECK(nextFontZoomPx(71, kFontZoomStepPx) == 72);
    CHECK(nextFontZoomPx(72, kFontZoomStepPx) == 72);
    CHECK(nextFontZoomPx(7, -kFontZoomStepPx) == 6);
    CHECK(nextFontZoomPx(6, -kFontZoomStepPx) == 6);

    // A configured size outside the range snaps to the nearest bound on the
    // first step, whichever direction that step takes.
    CHECK(nextFontZoomPx(3, kFontZoomStepPx) == 6);
    CHECK(nextFontZoomPx(3, -kFontZoomStepPx) == 6);
    CHECK(nextFontZoomPx(100, kFontZoomStepPx) == 72);
    CHECK(nextFontZoomPx(100, -kFontZoomStepPx) == 72);
    // A large first step only snaps; it never jumps past the bound.
    CHECK(nextFontZoomPx(3, 10) == 6);
    CHECK(nextFontZoomPx(100, -10) == 72);
}

// [input] mac_option_as_meta is parsed and diffed on every platform (only
// macOS consumes it at runtime), so one config file stays portable.
void testMacOptionAsMetaConfig() {
    const std::string path = "/tmp/popterm-config-mac-option.toml";
    writeAll(path, "[input]\nmac_option_as_meta = true\n");
    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.macOptionAsMeta);

    // Missing or explicitly false: no diff against the defaults.
    Config base;
    base.theme = makeDefaultTheme();  // load() starts from the preset palette
    CHECK(!base.macOptionAsMeta);
    writeAll(path, "[input]\nmac_option_as_meta = false\n");
    std::string offErr;
    const Config off = loadConfig(path, &offErr);
    CHECK(offErr.empty());
    CHECK(off.diff(base).empty());

    // diff emits the key only when it changed, and the value round-trips
    // through patchFile.
    const auto updates = cfg.diff(base);
    CHECK(valueOf(updates, "input.mac_option_as_meta") == "true");
    std::remove(path.c_str());
    CHECK(Config::patchFile(path, updates));
    std::string reloadErr;
    const Config reloaded = loadConfig(path, &reloadErr);
    CHECK(reloadErr.empty());
    CHECK(reloaded.macOptionAsMeta);

    // A malformed value warns and leaves the default in place.
    writeAll(path, "[input]\nmac_option_as_meta = \"maybe\"\n");
    std::string badErr;
    const Config bad = loadConfig(path, &badErr);
    CHECK(contains(badErr, "input.mac_option_as_meta"));
    CHECK(contains(badErr, "expected true/false"));
    CHECK(!bad.macOptionAsMeta);

    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

void testThemeConfig() {
    const std::string path = "/tmp/popterm-config-theme-test.toml";
    std::remove(path.c_str());
    {
        std::ofstream out(path);
        // Deliberately put the Alacritty colour overrides before [theme] name:
        // the preset must still be applied first, then the explicit values.
        out << "[colors.normal]\n"
            << "red = \"#ff0000\"\n"
            << "\n"
            << "[theme]\n"
            << "name = \"nord\"\n"
            << "background = \"#010203\"\n"
            << "\n"
            << "[app]\n"
            << "language = \"zh\"\n";
    }

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.language == "zh");
    CHECK(cfg.themeName == "nord");
    CHECK(cfg.theme.defaultBg == Color::rgb(0x01, 0x02, 0x03));
    // Nord's default foreground survives while the pasted red overrides it.
    CHECK(cfg.theme.defaultFg == Color::rgb(0xD8, 0xDE, 0xE9));
    CHECK(cfg.theme.palette[1] == Color::rgb(0xFF, 0x00, 0x00));
    CHECK(cfg.theme.palette[0] == Color::rgb(0x3B, 0x42, 0x52));

    const Config base;
    const auto diff = cfg.diff(base);
    CHECK(valueOf(diff, "app.language") == "\"zh\"");
    CHECK(valueOf(diff, "theme.name") == "\"nord\"");
    CHECK(valueOf(diff, "theme.background") == "\"#010203\"");

    std::remove(path.c_str());
}

void testThemeFileConfig() {
    const std::string themePath = "/tmp/popterm-config-theme-file.toml";
    {
        std::ofstream out(themePath);
        out << "[colors.primary]\n"
            << "background = \"#123456\"\n"
            << "foreground = \"#abcdef\"\n";
    }
    const std::string path = "/tmp/popterm-config-theme-file-config.toml";
    {
        std::ofstream out(path);
        out << "[theme]\n"
            << "file = \"" << themePath << "\"\n";
    }

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.themeFile == themePath);
    CHECK(cfg.theme.defaultBg == Color::rgb(0x12, 0x34, 0x56));
    CHECK(cfg.theme.defaultFg == Color::rgb(0xAB, 0xCD, 0xEF));

    std::remove(path.c_str());
    std::remove(themePath.c_str());
}

// A bad key must not discard valid settings; the bad value is skipped.
void testInvalidKeyKeepsValid() {
    const std::string path = "/tmp/popterm-config-invalid-key.toml";
    writeAll(path,
             "[font]\n"
             "size = 18\n"
             "line_height = nope\n"
             "\n"
             "[keys]\n"
             "copy = \"f13\"\n"
             "\n"
             "[app]\n"
             "language = \"klingon\"\n"
             "prewarm = false\n");

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(!err.empty());
    CHECK(contains(err, "line_height"));
    CHECK(contains(err, "language"));
    CHECK(cfg.font.px == 18);
    CHECK(cfg.font.lineHeight == 1.0f);  // default, not half-applied
    CHECK(cfg.keyCopy == "f13");
    CHECK(cfg.language == "auto");
    CHECK(!cfg.prewarm);

    // A palette with a bad entry is rejected whole instead of half-applied.
    const std::string palettePath = "/tmp/popterm-config-bad-palette.toml";
    writeAll(palettePath,
             "[theme]\n"
             "palette = [\"#ffffff\", \"not-a-colour\"]\n"
             "background = \"#010203\"\n");
    std::string paletteErr;
    const Config paletteCfg = loadConfig(palettePath, &paletteErr);
    CHECK(!paletteErr.empty());
    CHECK(paletteCfg.theme.palette[0] == makeDefaultTheme().palette[0]);
    CHECK(paletteCfg.theme.defaultBg == Color::rgb(0x01, 0x02, 0x03));

    std::remove(path.c_str());
    std::remove(palettePath.c_str());
}

void testMultiLinePalette() {
    const std::string path = "/tmp/popterm-config-multiline.toml";
    writeAll(path,
             "[theme]\n"
             "background = \"#101010\"\n"
             "palette = [\n"
             "  \"#000000\",  # black\n"
             "  '#ff0000',\n"
             "  \"#00ff00\",\n"
             "]\n"
             "\n"
             "[unknown]\n"
             "values = [\n"
             "  \"a\",\n"
             "  \"b\",\n"
             "]\n"
             "\n"
             "[font]\n"
             "size = 16\n");

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.theme.defaultBg == Color::rgb(0x10, 0x10, 0x10));
    CHECK(cfg.theme.palette[0] == Color::rgb(0x00, 0x00, 0x00));
    CHECK(cfg.theme.palette[1] == Color::rgb(0xFF, 0x00, 0x00));
    CHECK(cfg.theme.palette[2] == Color::rgb(0x00, 0xFF, 0x00));
    CHECK(cfg.theme.palette[3] == makeDefaultTheme().palette[3]);
    CHECK(cfg.font.px == 16);
    std::remove(path.c_str());
}

void testLanguageSpellings() {
    const char* const chinese[] = {"zh",     "ZH",      "zh-CN",
                                   "zh_CN",  "zh-Hans", "zh-Hant",
                                   "Chinese", "chinese"};
    const char* const english[] = {"en", "EN", "en-US", "en_US", "English",
                                   "ENGLISH"};
    const std::string path = "/tmp/popterm-config-language.toml";

    for (const char* spelling : chinese) {
        writeAll(path, std::string("[app]\nlanguage = \"") + spelling + "\"\n");
        std::string err;
        const Config cfg = loadConfig(path, &err);
        CHECK(err.empty());
        CHECK(cfg.language == "zh");
    }
    for (const char* spelling : english) {
        writeAll(path, std::string("[app]\nlanguage = \"") + spelling + "\"\n");
        std::string err;
        const Config cfg = loadConfig(path, &err);
        CHECK(err.empty());
        CHECK(cfg.language == "en");
    }
    writeAll(path, "[app]\nlanguage = \"auto\"\n");
    std::string err;
    CHECK(loadConfig(path, &err).language == "auto");
    CHECK(err.empty());
    std::remove(path.c_str());
}

void testAlphaColors() {
    const std::string path = "/tmp/popterm-config-alpha.toml";
    writeAll(path,
             "[theme]\n"
             "background = \"#11223380\"\n"
             "palette = [\"#a1b2c3ff\", \"#01020304\"]\n"
             "\n"
             "[colors.primary]\n"
             "foreground = \"#abcdef99\"\n"
             "\n"
             "[colors.normal]\n"
             "red = \"#ff000080\"\n");

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.theme.defaultBg == Color::rgb(0x11, 0x22, 0x33));
    CHECK(cfg.theme.defaultFg == Color::rgb(0xAB, 0xCD, 0xEF));
    CHECK(cfg.theme.palette[0] == Color::rgb(0xA1, 0xB2, 0xC3));
    CHECK(cfg.theme.palette[1] == Color::rgb(0xFF, 0x00, 0x00));
    std::remove(path.c_str());
}

// CellForeground/CellBackground stay sentinels even when they appear before
// the default they refer to.
void testColorSentinels() {
    const std::string path = "/tmp/popterm-config-sentinels.toml";
    writeAll(path,
             "[colors.normal]\n"
             "black = \"CellBackground\"\n"
             "\n"
             "[colors.cursor]\n"
             "cursor = \"CellForeground\"\n"
             "\n"
             "[colors.primary]\n"
             "background = \"#202020\"\n"
             "foreground = \"#dddddd\"\n");

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.theme.defaultBg == Color::rgb(0x20, 0x20, 0x20));
    CHECK(cfg.theme.palette[0].isDefaultBg());
    CHECK(cfg.theme.cursor.isDefaultFg());
    std::remove(path.c_str());
}

void testQuoteEscapes() {
    Config base;
    base.theme = makeDefaultTheme();
    Config changed = base;
    changed.shell = "a\"b\nc\td\\e\x01";
    const auto diff = changed.diff(base);
    const std::string value = valueOf(diff, "term.shell");
    CHECK(value != "<missing>");
    CHECK(contains(value, "\\\""));
    CHECK(contains(value, "\\n"));
    CHECK(contains(value, "\\t"));
    CHECK(contains(value, "\\\\"));
    CHECK(contains(value, "\\u0001"));
    CHECK(!contains(value, "\n"));

    // The escaped text must round-trip through the parser.
    const std::string path = "/tmp/popterm-config-escapes.toml";
    std::remove(path.c_str());
    std::string err;
    CHECK(Config::patchFile(path, {{"term.shell", value}}));
    const Config loaded = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(loaded.shell == changed.shell);
    std::remove(path.c_str());
}

void testPatchInlineCommentsAndCrlf() {
    const std::string path = "/tmp/popterm-config-crlf.toml";
    writeAll(path,
             "# header\r\n"
             "[font]\r\n"
             "size = 14 # keep note\r\n"
             "# standalone\r\n"
             "\r\n"
             "[keys]\r\n"
             "copy = \"ctrl+c\"\t# copy key\r\n");

    std::string err;
    CHECK(Config::patchFile(
        path, {{"font.size", "18"}, {"keys.copy", "\"super+c\""}}));
    const std::string text = readAll(path);
    CHECK(contains(text, "size = 18 # keep note"));
    CHECK(contains(text, "copy = \"super+c\"\t# copy key"));
    CHECK(contains(text, "# standalone"));
    CHECK(contains(text, "\r\n"));
    CHECK(!hasLoneLf(text));

    const Config loaded = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(loaded.font.px == 18);
    CHECK(loaded.keyCopy == "super+c");

    // Replacing a multi-line array drops its continuation lines.
    const std::string arrayPath = "/tmp/popterm-config-array-patch.toml";
    writeAll(arrayPath,
             "[theme]\n"
             "palette = [\n"
             "  \"#000000\",\n"
             "  \"#ffffff\",\n"
             "]\n"
             "background = \"#111111\"\n");
    std::string arrayErr;
    CHECK(Config::patchFile(arrayPath,
                            {{"theme.palette", "[\"#222222\"]"}}));
    const std::string arrayText = readAll(arrayPath);
    CHECK(contains(arrayText, "palette = [\"#222222\"]"));
    CHECK(!contains(arrayText, "#ffffff"));
    CHECK(!contains(arrayText, "#000000"));
    const Config arrayCfg = loadConfig(arrayPath, &arrayErr);
    CHECK(arrayErr.empty());
    CHECK(arrayCfg.theme.palette[0] == Color::rgb(0x22, 0x22, 0x22));

    std::remove(path.c_str());
    std::remove(arrayPath.c_str());
}

void testThemeNameFilePrecedence() {
    const std::string themePath = "/tmp/popterm-config-precedence-theme.toml";
    writeAll(themePath,
             "[colors.primary]\n"
             "background = \"#123456\"\n"
             "foreground = \"#abcdef\"\n");

    // A successfully loaded file outranks a preset name, even when the name
    // line comes after it.
    const std::string path = "/tmp/popterm-config-precedence.toml";
    writeAll(path, "[theme]\n"
                   "file = \"" + themePath + "\"\n"
                   "name = \"nord\"\n");
    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.themeFile == themePath);
    CHECK(cfg.themeName.empty());
    CHECK(cfg.theme.defaultBg == Color::rgb(0x12, 0x34, 0x56));
    CHECK(cfg.theme.defaultFg == Color::rgb(0xAB, 0xCD, 0xEF));

    // A failed file leaves themeFile empty and lets the preset name apply.
    const std::string missing = "/tmp/popterm-config-no-such-theme.toml";
    std::remove(missing.c_str());
    writeAll(path, "[theme]\n"
                   "file = \"" + missing + "\"\n"
                   "name = \"nord\"\n");
    std::string missingErr;
    const Config fallback = loadConfig(path, &missingErr);
    CHECK(missingErr.empty());
    CHECK(fallback.themeFile.empty());
    CHECK(fallback.themeName == "nord");
    CHECK(fallback.theme.defaultBg == Color::rgb(0x2E, 0x34, 0x40));

    std::remove(path.c_str());
    std::remove(themePath.c_str());
}

void testUnknownThemeName() {
    const std::string path = "/tmp/popterm-config-unknown-theme.toml";
    writeAll(path, "[theme]\nname = \"definitely-not-a-theme\"\n");
    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());  // a typo warns, it does not fail the file
    CHECK(cfg.themeName == "catppuccin-mocha");
    CHECK(cfg.theme.defaultBg == makeDefaultTheme().defaultBg);

    Config base;
    base.theme = makeDefaultTheme();
    const auto diff = cfg.diff(base);
    CHECK(valueOf(diff, "theme.name") == "<missing>");
    std::remove(path.c_str());
}

void testCustomThemeSelectionRoundTrips() {
    // Current config: Nord by name, plus a theme file (e.g. an import).
    Config base;
    base.theme = makeDefaultTheme();
    applyThemePreset(2, &base.theme);  // Nord
    base.themeName = "nord";
    base.themeFile = "/tmp/popterm-custom-source.toml";

    // Selecting the combo's "Custom" entry clears name/file and keeps the
    // colours currently on screen.
    Config custom = base;
    custom.themeName.clear();
    custom.themeFile.clear();
    const auto diff = custom.diff(base);
    CHECK(valueOf(diff, "theme.name") == "\"\"");
    CHECK(valueOf(diff, "theme.file") == "\"\"");
    // With no preset to restore them, the base colours must be emitted too.
    CHECK(valueOf(diff, "theme.background") != "<missing>");
    CHECK(valueOf(diff, "theme.foreground") != "<missing>");
    CHECK(valueOf(diff, "theme.cursor") != "<missing>");
    CHECK(valueOf(diff, "theme.selection") != "<missing>");
    CHECK(valueOf(diff, "theme.palette") != "<missing>");

    // Round-trip through a real config file: name/file disappear, colours
    // survive a reload instead of snapping back to the default preset.
    const std::string path = "/tmp/popterm-config-custom-theme.toml";
    writeAll(path, "[theme]\nname = \"nord\"\n");
    std::string err;
    const Config before = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(before.themeName == "nord");

    Config after = before;
    after.themeName.clear();
    after.themeFile.clear();
    CHECK(Config::patchFile(path, after.diff(before)));
    const Config reloaded = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(reloaded.themeName.empty());
    CHECK(reloaded.themeFile.empty());
    CHECK(reloaded.theme.defaultBg == before.theme.defaultBg);
    CHECK(reloaded.theme.defaultFg == before.theme.defaultFg);
    CHECK(reloaded.theme.cursor == before.theme.cursor);
    CHECK(reloaded.theme.selection == before.theme.selection);
    for (int i = 0; i < 16; ++i) {
        CHECK(reloaded.theme.palette[i] == before.theme.palette[i]);
    }
    std::remove(path.c_str());

    // Selecting a preset afterwards clears the file and emits its palette.
    Config fromFile = before;
    fromFile.themeFile = "/tmp/popterm-custom-source.toml";
    Config preset = fromFile;
    applyThemePreset(1, &preset.theme);
    preset.themeName = themePresetSlug(1);
    preset.themeFile.clear();
    const auto presetDiff = preset.diff(fromFile);
    CHECK(valueOf(presetDiff, "theme.file") == "\"\"");
    CHECK(valueOf(presetDiff, "theme.name") ==
          std::string("\"") + themePresetSlug(1) + "\"");
    CHECK(valueOf(presetDiff, "theme.palette") != "<missing>");
}

void testPaletteDiffOnPresetSwitch() {
    Config base;
    base.theme = makeDefaultTheme();

    Config preset = base;
    applyThemePreset(2, &preset.theme);  // Nord
    preset.themeName = "nord";
    const auto diff = preset.diff(base);
    const std::string palette = valueOf(diff, "theme.palette");
    CHECK(palette != "<missing>");
    CHECK(contains(palette, "\"#3b4252\""));
    CHECK(contains(palette, "\"#bf616a\""));
    CHECK(countChar(palette, ',') == 15);  // exactly 16 colours

    // A changed custom palette is emitted even when the preset name is equal.
    Config custom = base;
    custom.theme.palette[3] = Color::rgb(0x01, 0x02, 0x03);
    CHECK(valueOf(custom.diff(base), "theme.palette") != "<missing>");

    // Imported explicit palette + preset switch must survive patch/reload.
    const std::string path = "/tmp/popterm-config-palette-switch.toml";
    writeAll(path,
             "[theme]\n"
             "background = \"#000000\"\n"
             "palette = [\n"
             "  \"#010101\",\n"
             "  \"#020202\",\n"
             "  \"#030303\",\n"
             "]\n");
    std::string err;
    const Config imported = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(imported.themeName == "catppuccin-mocha");
    CHECK(imported.theme.palette[0] == Color::rgb(0x01, 0x01, 0x01));

    Config next = imported;
    applyThemePreset(2, &next.theme);
    next.themeName = "nord";
    next.themeFile.clear();
    std::string patchErr;
    CHECK(Config::patchFile(path, next.diff(imported)));

    const Config reloaded = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(reloaded.themeName == "nord");
    CHECK(reloaded.theme.defaultBg == Color::rgb(0x2E, 0x34, 0x40));
    CHECK(reloaded.theme.palette[0] == Color::rgb(0x3B, 0x42, 0x52));
    CHECK(reloaded.theme.palette[1] == Color::rgb(0xBF, 0x61, 0x6A));

    std::remove(path.c_str());
}

void testThemeFileFailureState() {
    const std::string garbage = "/tmp/popterm-config-garbage-theme.txt";
    writeAll(garbage, "this is not a theme\n");
    const std::string path = "/tmp/popterm-config-failed-theme.toml";
    writeAll(path, "[theme]\nfile = \"" + garbage + "\"\n");

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());        // file problems are warnings for the app
    CHECK(cfg.themeFile.empty());
    CHECK(cfg.themeName == "catppuccin-mocha");
    CHECK(cfg.theme.defaultBg == makeDefaultTheme().defaultBg);

    std::remove(path.c_str());
    std::remove(garbage.c_str());
}

void testHomeExpansion() {
    const std::string home = "/tmp/popterm-config-home-test";
    std::error_code ec;
    std::filesystem::create_directories(home, ec);
    writeAll(home + "/theme.toml",
             "[colors.primary]\nbackground = \"#445566\"\n");

    const char* previous = std::getenv("HOME");
    const std::string saved = previous ? previous : "";
    setenv("HOME", home.c_str(), 1);

    const std::string path = home + "/config.toml";
    writeAll(path, "[theme]\nfile = \"~/theme.toml\"\n");
    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.themeFile == "~/theme.toml");
    CHECK(cfg.theme.defaultBg == Color::rgb(0x44, 0x55, 0x66));

    if (saved.empty()) {
        unsetenv("HOME");
    } else {
        setenv("HOME", saved.c_str(), 1);
    }
    std::remove(path.c_str());
    std::remove((home + "/theme.toml").c_str());
    std::filesystem::remove_all(home, ec);
}

// [theme] palette is the 16 ANSI colours by design: 17+ entries are ignored
// (with a log warning) instead of filling slots that diff/preset selection
// never read back.
void testPaletteOver16() {
    const std::string path = "/tmp/popterm-config-palette-300.toml";

    std::string text = "[theme]\npalette = [";
    for (int i = 0; i < 300; ++i) {
        if (i != 0) text += ", ";
        text += "\"#010203\"";
    }
    text += "]\n";
    writeAll(path, text);

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.theme.palette[15] == Color::rgb(0x01, 0x02, 0x03));
    // Slots past the ANSI 16 keep the default palette, not the 17th entry.
    const Theme defaults = makeDefaultTheme();
    CHECK(cfg.theme.palette[16] == defaults.palette[16]);
    CHECK(cfg.theme.palette[255] == defaults.palette[255]);

    // Exactly 17 entries: the last one is dropped at the boundary.
    writeAll(path,
             "[theme]\npalette = [\n"
             "  \"#010101\", \"#020202\", \"#030303\", \"#040404\",\n"
             "  \"#050505\", \"#060606\", \"#070707\", \"#080808\",\n"
             "  \"#090909\", \"#0a0a0a\", \"#0b0b0b\", \"#0c0c0c\",\n"
             "  \"#0d0d0d\", \"#0e0e0e\", \"#0f0f0f\", \"#101010\",\n"
             "  \"#111111\",\n"
             "]\n");
    const Config seventeen = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(seventeen.theme.palette[15] == Color::rgb(0x10, 0x10, 0x10));
    CHECK(seventeen.theme.palette[16] == defaults.palette[16]);

    // Selecting a preset afterwards emits exactly the stored 16 colours.
    Config next = cfg;
    applyThemePreset(2, &next.theme);  // Nord
    next.themeName = "nord";
    const std::string chosen = valueOf(next.diff(cfg), "theme.palette");
    CHECK(chosen != "<missing>");
    CHECK(countChar(chosen, ',') == 15);
    CHECK(contains(chosen, "\"#3b4252\""));
    CHECK(contains(chosen, "\"#bf616a\""));

    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// Read-only loading migrates in memory but leaves an old file and its backup
// path untouched.
void testLoadReadOnlyDoesNotWrite() {
    const std::string dir = makeTempDir("popterm-config-readonly");
    const std::string path = dir + "/config.toml";
    const std::string original =
        "[app]\n"
        "prewarm = false\n"
        "[font]\n"
        "size = 19\n";
    writeAll(path, original);

    auto loaded = Config::loadReadOnly(path);
    CHECK(loaded.has_value());
    if (loaded) {
        CHECK(loaded->config.configVersion == kConfigVersion);
        CHECK(!loaded->config.prewarm);
        CHECK(loaded->config.font.px == 19);
    }
    CHECK(readAll(path) == original);
    CHECK(!exists(path + ".bak"));

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

// A file written before versioning has no config_version: it is treated as
// v0, backed up byte-for-byte (BOM and CRLF included), migrated to the current
// version and patched in place. A second load must not migrate or back up
// again.
void testLegacyFileBacksUpAndMigrates() {
    const std::string dir = makeTempDir("popterm-config-legacy-version");
    const std::string path = dir + "/config.toml";
    const std::string original =
        "\xEF\xBB\xBF" "# pre-versioning\r\n"
        "[app]\r\n"
        "prewarm = false\r\n"
        "[font]\r\n"
        "size = 17\r\n";
    writeAll(path, original);

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.configVersion == kConfigVersion);
    CHECK(!cfg.prewarm);
    CHECK(cfg.font.px == 17);

    const std::string backup = path + ".bak";
    CHECK(exists(backup));
    CHECK(readAll(backup) == original);

    // The migration persists its version while leaving the rest of the file
    // alone: BOM, CRLF, comments and unrelated keys survive.
    const std::string patched = readAll(path);
    CHECK(patched.rfind("\xEF\xBB\xBF", 0) == 0);
    CHECK(contains(patched, "config_version = 1"));
    CHECK(contains(patched, "# pre-versioning"));
    CHECK(contains(patched, "prewarm = false"));
    CHECK(contains(patched, "size = 17"));
    CHECK(!hasLoneLf(patched));

    // The next load sees the current version: no new backup (the original
    // bytes stay), no migration warning, and the file is not rewritten.
    std::string reloadErr;
    loadConfig(path, &reloadErr);
    CHECK(reloadErr.empty());
    CHECK(readAll(backup) == original);
    CHECK(readAll(path) == patched);

    // A file that already declares the current version is not backed up and
    // produces no warning.
    const std::string current = dir + "/current.toml";
    writeAll(current, "[app]\nconfig_version = 1\nprewarm = false\n");
    std::string currentErr;
    const Config currentCfg = loadConfig(current, &currentErr);
    CHECK(currentErr.empty());
    CHECK(currentCfg.configVersion == kConfigVersion);
    CHECK(!currentCfg.prewarm);
    CHECK(!exists(current + ".bak"));

    std::filesystem::remove_all(dir);
}

// An explicit version 0 runs the same chain as a version-less file and is
// likewise patched back to the current version.
void testExplicitVersionZeroMigrates() {
    const std::string dir = makeTempDir("popterm-config-version-zero");
    const std::string path = dir + "/config.toml";
    const std::string original =
        "[app]\n"
        "config_version = 0\n"
        "language = \"zh\"\n"
        "\n"
        "[font]\n"
        "size = 19\n";
    writeAll(path, original);

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.configVersion == kConfigVersion);
    CHECK(cfg.language == "zh");
    CHECK(cfg.font.px == 19);
    CHECK(exists(path + ".bak"));
    CHECK(readAll(path + ".bak") == original);

    const std::string patched = readAll(path);
    CHECK(contains(patched, "config_version = 1"));
    CHECK(contains(patched, "language = \"zh\""));
    CHECK(contains(patched, "size = 19"));

    // Second load: version is current, so no new migration/backup.
    std::string reloadErr;
    loadConfig(path, &reloadErr);
    CHECK(reloadErr.empty());
    CHECK(readAll(path + ".bak") == original);
    CHECK(readAll(path) == patched);

    std::filesystem::remove_all(dir);
}

// A malformed config_version is a typo, not a pre-versioning file: it keeps
// its parse warning but must not overwrite the backup or rewrite the file.
void testMalformedVersionDoesNotBackUp() {
    const std::string dir = makeTempDir("popterm-config-version-invalid");
    const std::string path = dir + "/config.toml";
    const std::string original =
        "[app]\n"
        "config_version = \"1\"\n"
        "prewarm = false\n";
    writeAll(path, original);

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(contains(err, "config_version"));
    CHECK(contains(err, "non-negative integer"));
    CHECK(cfg.configVersion == kConfigVersion);
    CHECK(!cfg.prewarm);
    CHECK(!exists(path + ".bak"));
    CHECK(readAll(path) == original);

    // The last occurrence decides: a valid 0 followed by an invalid value is
    // still unusable, so it must not take the legacy migration path either.
    writeAll(path,
             "[app]\n"
             "config_version = 0\n"
             "config_version = \"1\"\n");
    std::string mixedErr;
    const Config mixed = loadConfig(path, &mixedErr);
    CHECK(contains(mixedErr, "config_version"));
    CHECK(mixed.configVersion == kConfigVersion);
    CHECK(!exists(path + ".bak"));
    CHECK(readAll(path) ==
          "[app]\nconfig_version = 0\nconfig_version = \"1\"\n");

    // Syntactically broken lines are unusable values too: an empty value and
    // a bare key must not fall back to the legacy migration path.
    writeAll(path, "[app]\nconfig_version =\n");
    std::string emptyErr;
    const Config empty = loadConfig(path, &emptyErr);
    CHECK(contains(emptyErr, "config_version"));
    CHECK(contains(emptyErr, "missing value"));
    CHECK(empty.configVersion == kConfigVersion);
    CHECK(!exists(path + ".bak"));
    CHECK(readAll(path) == "[app]\nconfig_version =\n");

    writeAll(path, "[app]\nconfig_version\n");
    std::string bareErr;
    const Config bare = loadConfig(path, &bareErr);
    CHECK(contains(bareErr, "config_version"));
    CHECK(bare.configVersion == kConfigVersion);
    CHECK(!exists(path + ".bak"));
    CHECK(readAll(path) == "[app]\nconfig_version\n");

    std::filesystem::remove_all(dir);
}

// A file from a newer build loads best-effort: warning, valid keys, no
// downgrade and no backup (nothing is migrated).
void testNewerVersionWarns() {
    const std::string dir = makeTempDir("popterm-config-version-newer");
    const std::string path = dir + "/config.toml";
    writeAll(path,
             "[app]\n"
             "config_version = 99\n"
             "prewarm = false\n");

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(contains(err, "config_version"));
    CHECK(contains(err, "newer"));
    CHECK(cfg.configVersion == 99);
    CHECK(!cfg.prewarm);
    CHECK(!exists(path + ".bak"));

    std::filesystem::remove_all(dir);
}

// diff is value-based: a legacy Config differs from the default and is
// emitted; a Config loaded from a version-less file has already been migrated
// to the current version, so absence alone never produces a write.
void testConfigVersionDiff() {
    Config base;
    base.theme = makeDefaultTheme();

    Config legacy = base;
    legacy.configVersion = 0;
    CHECK(valueOf(legacy.diff(base), "app.config_version") == "0");

    Config current = base;
    CHECK(valueOf(current.diff(base), "app.config_version") == "<missing>");

    const std::string dir = makeTempDir("popterm-config-version-diff");
    const std::string path = dir + "/config.toml";
    writeAll(path, "[app]\nprewarm = true\n");
    std::string err;
    const Config loaded = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(loaded.configVersion == kConfigVersion);
    CHECK(valueOf(loaded.diff(base), "app.config_version") == "<missing>");

    std::filesystem::remove_all(dir);
}

void testMigrationIdempotent() {
    Config cfg;
    cfg.configVersion = 0;
    cfg.font.px = 21;
    cfg.keyCopy.clear();
    cfg.theme.defaultBg = Color::rgb(1, 2, 3);

    const Config once = migrateOrFail(cfg, 0, kConfigVersion);
    const Config twice = migrateOrFail(once, 0, kConfigVersion);
    CHECK(once.configVersion == kConfigVersion);
    CHECK(twice.configVersion == once.configVersion);
    CHECK(twice.font.px == once.font.px);
    CHECK(twice.keyCopy == once.keyCopy);
    CHECK(twice.theme.defaultBg == once.theme.defaultBg);
    for (int i = 0; i < 16; ++i) {
        CHECK(twice.theme.palette[i] == once.theme.palette[i]);
    }

    // A no-op range leaves the version alone; an out-of-range target is
    // clamped instead of stamping a version the binary does not know.
    const Config same = migrateOrFail(cfg, kConfigVersion, kConfigVersion);
    CHECK(same.configVersion == 0);
    const Config clamped = migrateOrFail(cfg, 0, kConfigVersion + 5);
    CHECK(clamped.configVersion == kConfigVersion);
}

// Result contract: a backwards range is the one unsupported migration (there
// is no downgrade step). Out-of-range bounds are clamped, as documented on
// migrateConfig.
void testMigrationRangeResult() {
    Config cfg;
    cfg.configVersion = 0;

    auto forward = migrateConfig(cfg, 0, kConfigVersion);
    CHECK(forward.has_value());
    if (forward) CHECK(forward->configVersion == kConfigVersion);

    auto negativeFrom = migrateConfig(cfg, -3, kConfigVersion);
    CHECK(negativeFrom.has_value());
    if (negativeFrom) {
        CHECK(negativeFrom->configVersion == kConfigVersion);
    }

    auto backwards = migrateConfig(cfg, kConfigVersion, 0);
    CHECK(!backwards.has_value());
    CHECK(!backwards.error().message.empty());
    CHECK(contains(backwards.error().message, "downgrade"));
}

// A missing file returns defaults without touching the disk.
void testMissingFileHasNoBackup() {
    const std::string dir = makeTempDir("popterm-config-missing");
    const std::string path = dir + "/config.toml";

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.configVersion == kConfigVersion);
    CHECK(cfg.font.px == Config{}.font.px);
    CHECK(!exists(path));
    CHECK(!exists(path + ".bak"));

    std::filesystem::remove_all(dir);
}

// The popup stacks normally unless the file opts back into quake-style
// pinning: a config with no always_on_top key must not float above other
// apps. The explicit true spelling still wins, so upgrading never removes the
// escape hatch.
void testWindowDefaults() {
    const std::string dir = makeTempDir("popterm-config-window-defaults");
    const std::string path = dir + "/config.toml";

    writeAll(path, "[window]\nopacity = 0.8\n");
    const Config plain = loadConfig(path);
    CHECK(!plain.window.alwaysOnTop);
    CHECK(plain.window.opacity > 0.79f && plain.window.opacity < 0.81f);

    writeAll(path, "[window]\nalways_on_top = true\n");
    const Config pinned = loadConfig(path);
    CHECK(pinned.window.alwaysOnTop);

    std::filesystem::remove_all(dir);
}

// Result contract: a missing file is Ok with defaults and no warnings; a path
// that exists but cannot be read (a directory) is Err with a message; a bad
// entry stays Ok and carries warnings, so a broken file never stops startup.
void testLoadResultContract() {
    const std::string dir = makeTempDir("popterm-config-load-result");
    const std::string missing = dir + "/missing.toml";

    auto absent = Config::load(missing);
    CHECK(absent.has_value());
    if (absent) {
        CHECK(absent->warnings.empty());
        CHECK(absent->config.path == missing);
        CHECK(absent->config.configVersion == kConfigVersion);
        CHECK(absent->config.font.px == Config{}.font.px);
        CHECK(absent->config.theme.defaultBg == makeDefaultTheme().defaultBg);
    }
    CHECK(!exists(missing));

    auto unreadable = Config::load(dir);  // a directory, not a config file
    CHECK(!unreadable.has_value());
    CHECK(!unreadable.error().message.empty());
    CHECK(contains(unreadable.error().message, dir));

    const std::string bad = dir + "/bad.toml";
    writeAll(bad, "[font]\nsize = 18\nline_height = nope\n");
    auto warned = Config::load(bad);
    CHECK(warned.has_value());
    if (warned) {
        CHECK(!warned->warnings.empty());
        CHECK(contains(warned->warnings, "line_height"));
        CHECK(warned->config.font.px == 18);
        CHECK(warned->config.font.lineHeight == 1.0f);
    }

    std::filesystem::remove_all(dir);
}

// Deprecated keys still load, with one warning per key per load. No production
// key is deprecated yet, so the loader takes the extra list that a schema row
// would otherwise supply (ConfigKey::deprecatedSince).
void testDeprecatedKeyWarnsOnce() {
    const std::string dir = makeTempDir("popterm-config-deprecated");
    const std::string path = dir + "/config.toml";
    writeAll(path,
             "[app]\n"
             "config_version = 1\n"
             "prewarm = false\n"
             "prewarm = true\n");

    const ConfigDeprecation deprecations[] = {
        {"app", "prewarm", 1, "use [app] language instead"},
    };
    std::string err;
    const Config cfg = loadConfig(path, deprecations, &err);
    CHECK(countSubstr(err, "deprecated") == 1);  // once per key, not per line
    CHECK(contains(err, "app.prewarm"));
    CHECK(contains(err, "use [app] language instead"));
    CHECK(cfg.prewarm);  // the deprecated key still loads

    // Without the hook the same file is silent.
    std::string plainErr;
    const Config plain = loadConfig(path, &plainErr);
    CHECK(plainErr.empty());
    CHECK(plain.prewarm);

    // An empty message falls back to the generic sentence.
    const ConfigDeprecation fallback[] = {{"app", "prewarm", 2, ""}};
    std::string fallbackErr;
    loadConfig(path, fallback, &fallbackErr);
    CHECK(contains(fallbackErr, "is deprecated since config version 2"));

    std::filesystem::remove_all(dir);
}

}  // namespace

int main() {
    testDiff();
    testPatchFile();
    testUiFontConfig();
    testTabsConfig();
    testOsc52Config();
    testCopyOnSelectConfig();
    testNotificationsConfig();
    testPaneConfig();
    testPaneDefaultBindings();
    testClearScreenConfig();
    testFontZoomConfig();
    testTogglePaneZoomConfig();
    testFontZoomClamp();
    testMacOptionAsMetaConfig();
    testThemeConfig();
    testThemeFileConfig();
    testInvalidKeyKeepsValid();
    testMultiLinePalette();
    testLanguageSpellings();
    testAlphaColors();
    testColorSentinels();
    testQuoteEscapes();
    testPatchInlineCommentsAndCrlf();
    testThemeNameFilePrecedence();
    testUnknownThemeName();
    testCustomThemeSelectionRoundTrips();
    testPaletteDiffOnPresetSwitch();
    testThemeFileFailureState();
    testHomeExpansion();
    testPaletteOver16();
    testLoadReadOnlyDoesNotWrite();
    testLegacyFileBacksUpAndMigrates();
    testExplicitVersionZeroMigrates();
    testMalformedVersionDoesNotBackUp();
    testNewerVersionWarns();
    testConfigVersionDiff();
    testMigrationIdempotent();
    testMigrationRangeResult();
    testMissingFileHasNoBackup();
    testLoadResultContract();
    testWindowDefaults();
    testDeprecatedKeyWarnsOnce();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all config tests passed\n");
    return EXIT_SUCCESS;
}
