// Theme picker choices/selection and settings validation (ImGui-free).
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "app/Config.h"
#include "app/ThemeSelection.h"
#include "core/Types.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,   \
                         __LINE__, #cond);                                \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

void writeFile(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    out << text;
}

// Config::load returns Result<ConfigLoadResult>; this keeps the tests focused
// on the loaded Config and reports an unexpected failure as a test failure.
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

std::string valueOf(
    const std::vector<std::pair<std::string, std::string>>& diff,
    const std::string& key) {
    for (const auto& entry : diff) {
        if (entry.first == key) return entry.second;
    }
    return "<missing>";
}

void testChoices() {
    const std::vector<ThemeChoice> choices = themeChoices();
    CHECK(choices.size() ==
          static_cast<std::size_t>(themePresetCount()) + 1);
    CHECK(choices.front().preset == -1);
    CHECK(choices.front().label == "Custom");
    for (int i = 0; i < themePresetCount(); ++i) {
        const ThemeChoice& choice = choices[static_cast<std::size_t>(i) + 1];
        CHECK(choice.preset == i);
        CHECK(choice.label == themePresetName(i));
    }

    // The caller supplies the translated "Custom" label.
    const std::vector<ThemeChoice> chinese = themeChoices("自定义");
    CHECK(chinese.front().label == "自定义");
}

void testSelectionRules() {
    Config cfg;
    cfg.theme = makeDefaultTheme();
    cfg.themeName = "catppuccin-mocha";
    CHECK(themeSelectedPreset(cfg) == 0);
    CHECK(themeSelection(cfg) == 1);  // index into themeChoices()

    // An external theme file is always Custom, even when the colours match.
    Config file = cfg;
    file.themeFile = "/tmp/popterm-theme-selection-active.toml";
    CHECK(themeSelectedPreset(file) == -1);
    CHECK(themeSelection(file) == 0);

    // No stored name is Custom even when the colours match a preset.
    Config unnamed = cfg;
    unnamed.themeName.clear();
    CHECK(themeSelectedPreset(unnamed) == -1);
    CHECK(themeSelection(unnamed) == 0);

    // Colour mismatch is Custom: the preset may not claim edited colours.
    Config mismatch = cfg;
    mismatch.theme.palette[3] = Color::rgb(0x01, 0x02, 0x03);
    CHECK(themeSelectedPreset(mismatch) == -1);

    // The name must be the matched preset's slug, not just any preset name.
    Config wrongName = cfg;
    applyThemePreset(2, &wrongName.theme);  // Nord colours
    wrongName.themeName = "gruvbox-dark";
    CHECK(themeSelectedPreset(wrongName) == -1);

    // An alias spelling is not the canonical slug, so the combo shows Custom
    // until canonicalizeThemeName() rewrites it.
    Config alias = cfg;
    applyThemePreset(5, &alias.theme);  // Tokyo Night colours
    alias.themeName = "tokyonight";
    CHECK(themeSelectedPreset(alias) == -1);
    CHECK(canonicalizeThemeName(&alias));
    CHECK(alias.themeName == "tokyo-night");
    CHECK(themeSelectedPreset(alias) == 5);
    CHECK(themeSelection(alias) == 6);
    CHECK(!canonicalizeThemeName(&alias));  // idempotent
}

void testSelectChoice() {
    Config cfg;
    cfg.theme = makeDefaultTheme();
    cfg.themeName = "catppuccin-mocha";
    cfg.themeFile = "/tmp/popterm-theme-selection-imported.toml";

    selectThemeChoice(&cfg, 2);  // Nord
    CHECK(cfg.themeName == "nord");
    CHECK(cfg.themeFile.empty());
    CHECK(matchThemePreset(cfg.theme) == 2);
    CHECK(cfg.theme.defaultBg == Color::rgb(0x2E, 0x34, 0x40));
    CHECK(cfg.theme.palette[4] == Color::rgb(0x81, 0xA1, 0xC1));

    const Config before = cfg;
    selectThemeChoice(&cfg, -1);  // Custom keeps the colours on screen
    CHECK(cfg.themeName.empty());
    CHECK(cfg.themeFile.empty());
    CHECK(cfg.theme.defaultBg == before.theme.defaultBg);
    CHECK(cfg.theme.defaultFg == before.theme.defaultFg);
    CHECK(cfg.theme.cursor == before.theme.cursor);
    CHECK(cfg.theme.selection == before.theme.selection);
    for (int i = 0; i < 16; ++i) {
        CHECK(cfg.theme.palette[i] == before.theme.palette[i]);
    }

    // An unknown preset index is not a silent "Custom".
    const Config unchanged = cfg;
    selectThemeChoice(&cfg, 99);
    CHECK(cfg.themeName == unchanged.themeName);
    CHECK(cfg.themeFile == unchanged.themeFile);
    CHECK(cfg.theme.defaultBg == unchanged.theme.defaultBg);
}

// The report order is historical: font, then enabled hotkeys, then theme.
void testValidationOrder() {
    Config cfg;
    cfg.theme = makeDefaultTheme();
    cfg.themeName = "catppuccin-mocha";
    CHECK(validateSettings(cfg, false).empty());

    Config bad = cfg;
    bad.font.path = "/tmp/popterm-no-such-font-for-selection-tests.ttf";
    bad.keyCopy = "super+nope";
    bad.themeName = "definitely-not-a-theme";

    // Terminal font wins when everything is invalid.
    std::string err = validateSettings(bad, false);
    CHECK(contains(err, "Font file not found"));
    CHECK(!contains(err, "keys.copy"));
    CHECK(!contains(err, "Unknown theme"));

    // The UI font path is checked right after the terminal font.
    bad.uiFont.path = "/tmp/popterm-no-such-ui-font-for-selection-tests.ttf";
    err = validateSettings(bad, false);
    CHECK(contains(err, "Font file not found"));
    bad.font.path.clear();
    err = validateSettings(bad, false);
    CHECK(contains(err, "UI font file not found"));
    CHECK(!contains(err, "keys.copy"));
    bad.uiFont.path.clear();

    // Hotkeys come before the theme checks.
    err = validateSettings(bad, false);
    CHECK(contains(err, "keys.copy"));
    CHECK(contains(err, "unknown key"));
    CHECK(!contains(err, "Unknown theme"));

    // Theme checks come last.
    bad.keyCopy = "super+c";
    err = validateSettings(bad, false);
    CHECK(contains(err, "Unknown theme"));
    CHECK(contains(err, "definitely-not-a-theme"));

    // The Chinese messages follow the same order.
    Config zhBad = cfg;
    zhBad.font.path = "/tmp/popterm-no-such-font-for-selection-tests.ttf";
    CHECK(contains(validateSettings(zhBad, true), "找不到字体文件"));
    zhBad.font.path.clear();
    zhBad.uiFont.path = "/tmp/popterm-no-such-ui-font-for-selection-tests.ttf";
    CHECK(contains(validateSettings(zhBad, true), "找不到界面字体文件"));
    zhBad.uiFont.path.clear();
    zhBad.keyCopy = "super+nope";
    CHECK(contains(validateSettings(zhBad, true), "快捷键"));
    zhBad.keyCopy = "super+c";
    zhBad.themeName = "definitely-not-a-theme";
    CHECK(contains(validateSettings(zhBad, true), "未知主题"));
}

void testThemeFileValidation() {
    Config cfg;
    cfg.theme = makeDefaultTheme();
    cfg.themeName.clear();

    const std::string missing =
        "/tmp/popterm-theme-selection-missing.toml";
    std::remove(missing.c_str());
    cfg.themeFile = missing;
    std::string err = validateSettings(cfg, false);
    CHECK(contains(err, "Theme file not found"));
    CHECK(contains(err, missing));

    // A file that exists but does not load reports the loader's error.
    const std::string garbage =
        "/tmp/popterm-theme-selection-garbage.toml";
    writeFile(garbage, "this is not a theme\n");
    cfg.themeFile = garbage;
    err = validateSettings(cfg, false);
    CHECK(contains(err, "no recognised colours"));
    std::remove(garbage.c_str());

    const std::string good = "/tmp/popterm-theme-selection-good.toml";
    writeFile(good, "[colors.primary]\nbackground = \"#010203\"\n");
    cfg.themeFile = good;
    CHECK(validateSettings(cfg, false).empty());
    std::remove(good.c_str());

    // Relative paths resolve against the config file, exactly like load().
    const std::string dir = "/tmp/popterm-theme-selection-relative";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    writeFile(dir + "/theme.toml",
              "[colors.primary]\nbackground = \"#0A0B0C\"\n");
    cfg.themeFile = "theme.toml";
    CHECK(validateSettings(cfg, false, dir + "/config.toml").empty());
    CHECK(!validateSettings(cfg, false).empty());  // no base: not resolvable
    std::filesystem::remove_all(dir, ec);
}

void testConfigLoadCanonicalizesAlias() {
    const std::string path = "/tmp/popterm-theme-selection-alias.toml";
    writeFile(path,
              "[app]\n"
              "config_version = 1\n"
              "\n"
              "[theme]\n"
              "name = \"tokyonight\"\n");
    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());  // the alias is accepted, not an error
    CHECK(cfg.themeName == "tokyo-night");  // canonical slug is stored
    CHECK(matchThemePreset(cfg.theme) == 5);
    CHECK(cfg.theme.defaultBg == Color::rgb(0x1A, 0x1B, 0x26));

    // A later diff therefore writes the canonical slug, not the alias.
    Config base;
    base.theme = makeDefaultTheme();
    CHECK(valueOf(cfg.diff(base), "theme.name") == "\"tokyo-night\"");
    std::remove(path.c_str());
}

void testMutableValidationCanonicalizes() {
    Config cfg;
    applyThemePreset(1, &cfg.theme);  // Catppuccin Latte colours
    cfg.themeName = "latte";

    // The const overload only validates; the mutable one rewrites the name.
    CHECK(validateSettings(cfg, false).empty());
    CHECK(cfg.themeName == "latte");
    CHECK(validateSettings(&cfg, false).empty());
    CHECK(cfg.themeName == "catppuccin-latte");
    CHECK(themeSelectedPreset(cfg) == 1);
}

}  // namespace

int main() {
    testChoices();
    testSelectionRules();
    testSelectChoice();
    testValidationOrder();
    testThemeFileValidation();
    testConfigLoadCanonicalizesAlias();
    testMutableValidationCanonicalizes();
    if (gFailures != 0) {
        std::fprintf(stderr, "%d theme selection check(s) failed\n",
                     gFailures);
        return 1;
    }
    std::printf("theme selection: all checks passed\n");
    return 0;
}
