// Config diff + in-place patching used by the settings UI.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/Config.h"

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

    std::string err;
    const bool ok = Config::patchFile(
        path,
        {{"font.size", "18"},
         {"font.line_height", "1.2"},
         {"keys.copy", "\"super+c\""},
         {"term.bell", "\"off\""}},
        &err);
    CHECK(ok);
    if (!ok) {
        std::fprintf(stderr, "patchFile: %s\n", err.c_str());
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
    const Config loaded = Config::load(path, &loadErr);
    CHECK(loadErr.empty());
    CHECK(loaded.font.px == 18);
    CHECK(loaded.font.lineHeight > 1.19f && loaded.font.lineHeight < 1.21f);
    CHECK(loaded.keyCopy == "super+c");
    CHECK(loaded.bell == BellMode::Off);
    CHECK(loaded.keyScrollUp == "ctrl+shift+up");  // untouched default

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
    const Config cfg = Config::load(path, &err);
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
    const Config cfg = Config::load(path, &err);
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
    const Config cfg = Config::load(path, &err);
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
    const Config cfg = Config::load(path, &err);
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
    const Config paletteCfg = Config::load(palettePath, &paletteErr);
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
    const Config cfg = Config::load(path, &err);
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
        const Config cfg = Config::load(path, &err);
        CHECK(err.empty());
        CHECK(cfg.language == "zh");
    }
    for (const char* spelling : english) {
        writeAll(path, std::string("[app]\nlanguage = \"") + spelling + "\"\n");
        std::string err;
        const Config cfg = Config::load(path, &err);
        CHECK(err.empty());
        CHECK(cfg.language == "en");
    }
    writeAll(path, "[app]\nlanguage = \"auto\"\n");
    std::string err;
    CHECK(Config::load(path, &err).language == "auto");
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
    const Config cfg = Config::load(path, &err);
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
    const Config cfg = Config::load(path, &err);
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
    CHECK(Config::patchFile(path, {{"term.shell", value}}, &err));
    const Config loaded = Config::load(path, &err);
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
        path, {{"font.size", "18"}, {"keys.copy", "\"super+c\""}}, &err));
    const std::string text = readAll(path);
    CHECK(contains(text, "size = 18 # keep note"));
    CHECK(contains(text, "copy = \"super+c\"\t# copy key"));
    CHECK(contains(text, "# standalone"));
    CHECK(contains(text, "\r\n"));
    CHECK(!hasLoneLf(text));

    const Config loaded = Config::load(path, &err);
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
                            {{"theme.palette", "[\"#222222\"]"}}, &arrayErr));
    const std::string arrayText = readAll(arrayPath);
    CHECK(contains(arrayText, "palette = [\"#222222\"]"));
    CHECK(!contains(arrayText, "#ffffff"));
    CHECK(!contains(arrayText, "#000000"));
    const Config arrayCfg = Config::load(arrayPath, &arrayErr);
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
    const Config cfg = Config::load(path, &err);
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
    const Config fallback = Config::load(path, &missingErr);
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
    const Config cfg = Config::load(path, &err);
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
    const Config before = Config::load(path, &err);
    CHECK(err.empty());
    CHECK(before.themeName == "nord");

    Config after = before;
    after.themeName.clear();
    after.themeFile.clear();
    CHECK(Config::patchFile(path, after.diff(before), &err));
    const Config reloaded = Config::load(path, &err);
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
    const Config imported = Config::load(path, &err);
    CHECK(err.empty());
    CHECK(imported.themeName == "catppuccin-mocha");
    CHECK(imported.theme.palette[0] == Color::rgb(0x01, 0x01, 0x01));

    Config next = imported;
    applyThemePreset(2, &next.theme);
    next.themeName = "nord";
    next.themeFile.clear();
    std::string patchErr;
    CHECK(Config::patchFile(path, next.diff(imported), &patchErr));

    const Config reloaded = Config::load(path, &err);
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
    const Config cfg = Config::load(path, &err);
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
    const Config cfg = Config::load(path, &err);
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

void testPaletteOver256() {
    std::string text = "[theme]\npalette = [";
    for (int i = 0; i < 300; ++i) {
        if (i != 0) text += ", ";
        text += "\"#010203\"";
    }
    text += "]\n";

    const std::string path = "/tmp/popterm-config-palette-300.toml";
    writeAll(path, text);
    std::string err;
    const Config cfg = Config::load(path, &err);
    CHECK(err.empty());
    CHECK(cfg.theme.palette[255] == Color::rgb(0x01, 0x02, 0x03));
    std::remove(path.c_str());
}

}  // namespace

int main() {
    testDiff();
    testPatchFile();
    testTabsConfig();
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
    testPaletteOver256();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all config tests passed\n");
    return EXIT_SUCCESS;
}
