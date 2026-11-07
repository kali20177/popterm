// Theme presets and theme-file import (Alacritty / Windows Terminal / iTerm2).
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

#include "core/ThemeIO.h"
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

bool near(int a, int b) { return a > b - 3 && a < b + 3; }

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

void writeFile(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    out << text;
}

// Result-returning loader with the old test ergonomics: an unexpected failure
// is counted and later checks read a default scheme. Tests that assert on the
// failure call loadThemeFile() directly.
ThemeScheme loadOrFail(const std::string& path) {
    auto loaded = loadThemeFile(path);
    if (!loaded) {
        std::fprintf(stderr, "loadThemeFile(%s) failed: %s\n", path.c_str(),
                     loaded.error().message.c_str());
        ++gFailures;
        return ThemeScheme{};
    }
    return std::move(*loaded);
}

ThemeScheme loadOrFail(const std::string& path,
                       const std::string& schemeName) {
    auto loaded = loadThemeFile(path, schemeName);
    if (!loaded) {
        std::fprintf(stderr, "loadThemeFile(%s, %s) failed: %s\n", path.c_str(),
                     schemeName.c_str(), loaded.error().message.c_str());
        ++gFailures;
        return ThemeScheme{};
    }
    return std::move(*loaded);
}

void testPresets() {
    CHECK(themePresetCount() == 6);
    CHECK(findThemePreset("nord") == 2);
    CHECK(findThemePreset("Nord") == 2);
    CHECK(findThemePreset("  Nord  ") == 2);
    CHECK(findThemePreset("tokyo-night") == 5);
    CHECK(findThemePreset("Tokyo Night") == 5);
    CHECK(findThemePreset("nope") == -1);

    // Compatibility aliases resolve to the same presets as their canonical
    // slugs, through the same case/space/underscore normalisation.
    CHECK(findThemePreset("tokyonight") == 5);
    CHECK(findThemePreset("TOKYONIGHT") == 5);
    CHECK(findThemePreset("  gruvbox  ") == 4);
    CHECK(findThemePreset("solarized") == 3);
    CHECK(findThemePreset("latte") == 1);
    CHECK(findThemePreset("catppuccin") == 0);
    CHECK(findThemePreset("tokyo_night") == 5);

    Theme theme = makeDefaultTheme();
    CHECK(matchThemePreset(theme) == 0);

    applyThemePreset(2, &theme);
    CHECK(theme.defaultBg == Color::rgb(0x2E, 0x34, 0x40));
    CHECK(theme.palette[4] == Color::rgb(0x81, 0xA1, 0xC1));
    CHECK(matchThemePreset(theme) == 2);

    theme.palette[3] = Color::rgb(0x01, 0x02, 0x03);
    CHECK(matchThemePreset(theme) == -1);
}

// Aliases are the compatibility path for preset renames: every target must be
// a current slug, and the resolver reports alias/deprecation status so callers
// (Config::load, the settings panel) can canonicalise and warn.
void testThemePresetAliases() {
    // Canonical slugs are unique, so an alias target can only mean one preset.
    for (int i = 0; i < themePresetCount(); ++i) {
        for (int j = i + 1; j < themePresetCount(); ++j) {
            CHECK(std::string(themePresetSlug(i)) != themePresetSlug(j));
        }
    }

    const std::span<const ThemePresetAlias> aliases = themePresetAliases();
    CHECK(!aliases.empty());
    for (std::size_t i = 0; i < aliases.size(); ++i) {
        const ThemePresetAlias& alias = aliases[i];
        CHECK(alias.alias != nullptr && *alias.alias != '\0');
        CHECK(alias.target != nullptr && *alias.target != '\0');
        // Every target resolves to a preset and is that preset's own slug.
        const int target = findThemePreset(alias.target);
        CHECK(target >= 0);
        if (target >= 0) {
            CHECK(std::string(themePresetSlug(target)) == alias.target);
        }

        bool wasAlias = false;
        bool deprecated = true;  // must be overwritten
        CHECK(canonicalThemePresetSlug(alias.alias, &wasAlias, &deprecated) ==
              alias.target);
        // wasAlias also proves the spelling does not shadow a canonical
        // slug/name: those match first and would report wasAlias == false.
        CHECK(wasAlias);
        CHECK(deprecated == alias.deprecated);

        for (std::size_t j = i + 1; j < aliases.size(); ++j) {
            CHECK(std::string(alias.alias) != aliases[j].alias);
        }
    }

    // Canonical slugs and display names never report alias/deprecation.
    bool wasAlias = true;
    bool deprecated = true;
    CHECK(canonicalThemePresetSlug("Nord", &wasAlias, &deprecated) == "nord");
    CHECK(!wasAlias);
    CHECK(!deprecated);
    wasAlias = true;
    deprecated = true;
    CHECK(canonicalThemePresetSlug("tokyo-night", &wasAlias, &deprecated) ==
          "tokyo-night");
    CHECK(!wasAlias);
    CHECK(!deprecated);

    // Unknown and empty spellings stay unknown.
    wasAlias = true;
    deprecated = true;
    CHECK(canonicalThemePresetSlug("definitely-not-a-theme", &wasAlias,
                                   &deprecated)
              .empty());
    CHECK(!wasAlias);
    CHECK(!deprecated);
    CHECK(canonicalThemePresetSlug("   ").empty());

    // The explicit-table overload is the query API for the deprecation path.
    // Production has no legacy spelling yet, so the test supplies one.
    const ThemePresetAlias legacy[] = {
        {"legacy-nord", "nord", true},
        {"tokyo-old", "tokyo-night", false},
    };
    wasAlias = false;
    deprecated = false;
    CHECK(canonicalThemePresetSlug("LEGACY_NORD", legacy, &wasAlias,
                                   &deprecated) == "nord");
    CHECK(wasAlias);
    CHECK(deprecated);
    CHECK(canonicalThemePresetSlug("Tokyo Old", legacy, &wasAlias,
                                   &deprecated) == "tokyo-night");
    CHECK(wasAlias);
    CHECK(!deprecated);

    // An alias pointing at a missing preset is refused instead of returning a
    // slug no preset owns.
    const ThemePresetAlias broken[] = {{"broken", "not-a-preset", false}};
    wasAlias = true;
    deprecated = true;
    CHECK(canonicalThemePresetSlug("broken", broken, &wasAlias, &deprecated)
              .empty());
    CHECK(!wasAlias);
    CHECK(!deprecated);
}

void testAlacritty() {
    const std::string path = "/tmp/popterm-theme-alacritty.toml";
    writeFile(path,
              "# theme comment\n"
              "[colors.primary]\n"
              "background = \"#101010\"\n"
              "foreground = \"#eeeeee\"\n"
              "dim_foreground = \"#777777\"\n"
              "[colors.normal]\n"
              "black = \"#000000\"\n"
              "red = \"#ff0000\"\n"
              "green = \"#00ff00\"\n"
              "yellow = \"#ffff00\"\n"
              "blue = \"#0000ff\"\n"
              "magenta = \"#ff00ff\"\n"
              "cyan = \"#00ffff\"\n"
              "white = \"#ffffff\"\n"
              "[colors.bright]\n"
              "black = \"#111111\"\n"
              "red = \"#ee0000\"\n"
              "[colors.cursor]\n"
              "cursor = \"#123456\"\n"
              "text = \"CellBackground\"\n"
              "[colors.selection]\n"
              "background = \"#333333\"\n");

    const ThemeScheme scheme = loadOrFail(path);
    CHECK(scheme.theme.defaultBg == Color::rgb(0x10, 0x10, 0x10));
    CHECK(scheme.theme.defaultFg == Color::rgb(0xEE, 0xEE, 0xEE));
    CHECK(scheme.theme.palette[1] == Color::rgb(0xFF, 0x00, 0x00));
    CHECK(scheme.theme.palette[8] == Color::rgb(0x11, 0x11, 0x11));
    CHECK(scheme.theme.palette[9] == Color::rgb(0xEE, 0x00, 0x00));
    CHECK(scheme.theme.cursor == Color::rgb(0x12, 0x34, 0x56));
    CHECK(scheme.theme.selection == Color::rgb(0x33, 0x33, 0x33));
    // Untouched entries keep the default cube default theme values.
    CHECK(scheme.theme.palette[2] == Color::rgb(0x00, 0xFF, 0x00));
    std::remove(path.c_str());
}

void testAlacrittySingleQuotesAndBom() {
    const std::string path = "/tmp/popterm-theme-literal.toml";
    writeFile(path,
              "\xEF\xBB\xBF"  // UTF-8 BOM
              "[colors.primary]\n"
              "background = '#101010' # trailing # comment\n"
              "foreground = '#abcdef'\n"
              "[colors.normal]\n"
              "red = '#ff0000'  # the '#' inside quotes is not a comment\n"
              "[colors.cursor]\n"
              "cursor = \"#123456\"\n");
    const ThemeScheme scheme = loadOrFail(path);
    CHECK(scheme.theme.defaultBg == Color::rgb(0x10, 0x10, 0x10));
    CHECK(scheme.theme.defaultFg == Color::rgb(0xAB, 0xCD, 0xEF));
    CHECK(scheme.theme.palette[1] == Color::rgb(0xFF, 0x00, 0x00));
    CHECK(scheme.theme.cursor == Color::rgb(0x12, 0x34, 0x56));
    std::remove(path.c_str());
}

void testAlacrittyCellSentinels() {
    // The sentinel is written before the default it refers to: it must stay a
    // sentinel instead of capturing the old default.
    const std::string path = "/tmp/popterm-theme-cells.toml";
    writeFile(path,
              "[colors.normal]\n"
              "black = \"CellBackground\"\n"
              "[colors.primary]\n"
              "background = \"#202020\"\n"
              "foreground = \"#dddddd\"\n"
              "[colors.cursor]\n"
              "cursor = \"CellForeground\"\n");
    const ThemeScheme scheme = loadOrFail(path);
    CHECK(scheme.theme.defaultBg == Color::rgb(0x20, 0x20, 0x20));
    CHECK(scheme.theme.palette[0].isDefaultBg());
    CHECK(scheme.theme.cursor.isDefaultFg());
    std::remove(path.c_str());
}

void testWindowsTerminal() {
    const std::string path = "/tmp/popterm-theme-wt.json";
    writeFile(path,
              "{\n"
              "  \"name\": \"Test Scheme\",\n"
              "  \"background\": \"#1A1B26\",\n"
              "  \"foreground\": \"#C0CAF5\",\n"
              "  \"cursorColor\": \"#FF0000\",\n"
              "  \"selectionBackground\": \"#33467C\",\n"
              "  \"red\": \"#F7768E\",\n"
              "  \"purple\": \"#BB9AF7\",\n"
              "  \"brightBlue\": \"#7AA2F7\",\n"
              "  \"brightWhite\": \"#FFFFFF\"\n"
              "}\n");
    const ThemeScheme scheme = loadOrFail(path);
    CHECK(scheme.name == "Test Scheme");
    CHECK(scheme.theme.defaultBg == Color::rgb(0x1A, 0x1B, 0x26));
    CHECK(scheme.theme.defaultFg == Color::rgb(0xC0, 0xCA, 0xF5));
    CHECK(scheme.theme.cursor == Color::rgb(0xFF, 0x00, 0x00));
    CHECK(scheme.theme.selection == Color::rgb(0x33, 0x46, 0x7C));
    CHECK(scheme.theme.palette[1] == Color::rgb(0xF7, 0x76, 0x8E));
    CHECK(scheme.theme.palette[5] == Color::rgb(0xBB, 0x9A, 0xF7));
    CHECK(scheme.theme.palette[12] == Color::rgb(0x7A, 0xA2, 0xF7));
    CHECK(scheme.theme.palette[15] == Color::rgb(0xFF, 0xFF, 0xFF));
    std::remove(path.c_str());
}

// A full settings.json must not mix colours across schemes or profiles.
void testWindowsTerminalSettingsJson() {
    const std::string path = "/tmp/popterm-theme-wt-settings.json";
    writeFile(path,
              "{\n"
              "  // JSONC comments and trailing commas are allowed\n"
              "  \"profiles\": {\n"
              "    \"list\": [\n"
              "      { \"name\": \"Profile Name\", \"colorScheme\": \"Second\" },\n"
              "    ]\n"
              "  },\n"
              "  \"schemes\": [\n"
              "    {\n"
              "      \"name\": \"First\",\n"
              "      \"background\": \"#111111\",\n"
              "      \"foreground\": \"#EEEEEE\",\n"
              "      \"red\": \"#FF0000\",\n"
              "    },\n"
              "    {\n"
              "      \"name\": \"Second\",\n"
              "      \"background\": \"#222222\",\n"
              "      \"foreground\": \"#DDDDDD\",\n"
              "      \"red\": \"#00FF00\",\n"
              "    },\n"
              "  ],\n"
              "}\n");

    const ThemeScheme scheme = loadOrFail(path, "Second");
    CHECK(scheme.name == "Second");  // the scheme name, not the profile name
    CHECK(scheme.theme.defaultBg == Color::rgb(0x22, 0x22, 0x22));
    CHECK(scheme.theme.defaultFg == Color::rgb(0xDD, 0xDD, 0xDD));
    CHECK(scheme.theme.palette[1] == Color::rgb(0x00, 0xFF, 0x00));

    // Selector matching is case-insensitive.
    const ThemeScheme lower = loadOrFail(path, "second");
    CHECK(lower.name == "Second");
    CHECK(lower.theme.defaultBg == Color::rgb(0x22, 0x22, 0x22));

    // Several schemes without a selector: fail and list the names.
    auto ambiguous = loadThemeFile(path);
    CHECK(!ambiguous.has_value());
    if (!ambiguous) {
        CHECK(contains(ambiguous.error().message, "First"));
        CHECK(contains(ambiguous.error().message, "Second"));
        CHECK(contains(ambiguous.error().message, "--scheme"));
    }

    // Unknown selector.
    auto missing = loadThemeFile(path, "Nope");
    CHECK(!missing.has_value());
    if (!missing) {
        CHECK(contains(missing.error().message, "Nope"));
        CHECK(contains(missing.error().message, "First"));
    }
    std::remove(path.c_str());
}

void testIterm() {
    const std::string path = "/tmp/popterm-theme-iterm.itermcolors";
    writeFile(path,
              "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
              "<plist version=\"1.0\">\n"
              "<dict>\n"
              "  <key>Name</key><string>iTerm Test</string>\n"
              "  <key>Background Color</key>\n"
              "  <dict>\n"
              "    <key>Red Component</key><real>0.1019607843</real>\n"
              "    <key>Green Component</key><real>0.2</real>\n"
              "    <key>Blue Component</key><real>0.3</real>\n"
              "    <key>Color Space</key><string>sRGB</string>\n"
              "  </dict>\n"
              "  <key>Ansi 0 Color</key>\n"
              "  <dict>\n"
              "    <key>Red Component</key><integer>65535</integer>\n"
              "    <key>Green Component</key><integer>0</integer>\n"
              "    <key>Blue Component</key><integer>0</integer>\n"
              "  </dict>\n"
              "</dict>\n"
              "</plist>\n");
    const ThemeScheme scheme = loadOrFail(path);
    CHECK(scheme.name == "iTerm Test");
    const uint32_t bg = scheme.theme.defaultBg.rgbValue();
    CHECK(near(static_cast<int>((bg >> 16) & 0xFF), 26));
    CHECK(near(static_cast<int>((bg >> 8) & 0xFF), 51));
    CHECK(near(static_cast<int>(bg & 0xFF), 77));
    CHECK(scheme.theme.palette[0] == Color::rgb(0xFF, 0x00, 0x00));
    std::remove(path.c_str());
}

// The plist tag decides the scale: <integer>1</integer> is 1/65535, not 1.0.
void testItermIntegerScale() {
    const std::string path = "/tmp/popterm-theme-iterm-int.itermcolors";
    writeFile(path,
              "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
              "<plist version=\"1.0\"><dict>\n"
              "  <key>Ansi 1 Color</key><dict>\n"
              "    <key>Red Component</key><integer>1</integer>\n"
              "    <key>Green Component</key><integer>65535</integer>\n"
              "    <key>Blue Component</key><integer>0</integer>\n"
              "  </dict>\n"
              "  <key>Ansi 2 Color</key><dict>\n"
              "    <key>Red Component</key><real>0.5</real>\n"
              "    <key>Green Component</key><real>0.0</real>\n"
              "    <key>Blue Component</key><real>1.0</real>\n"
              "  </dict>\n"
              "</dict></plist>\n");
    const ThemeScheme scheme = loadOrFail(path);
    CHECK(scheme.theme.palette[1] == Color::rgb(0x00, 0xFF, 0x00));
    CHECK(scheme.theme.palette[2] == Color::rgb(0x80, 0x00, 0xFF));
    std::remove(path.c_str());
}

void testEmptyAndGarbageRejected() {
    const std::string empty = "/tmp/popterm-theme-empty.toml";
    writeFile(empty, "");
    auto emptyResult = loadThemeFile(empty);
    CHECK(!emptyResult.has_value());
    CHECK(!emptyResult.error().message.empty());

    const std::string garbage = "/tmp/popterm-theme-garbage.toml";
    writeFile(garbage, "this is not a theme at all\n");
    auto garbageResult = loadThemeFile(garbage);
    CHECK(!garbageResult.has_value());
    CHECK(contains(garbageResult.error().message, "no recognised colours"));

    const std::string emptyJson = "/tmp/popterm-theme-empty.json";
    writeFile(emptyJson, "{}\n");
    auto jsonResult = loadThemeFile(emptyJson);
    CHECK(!jsonResult.has_value());
    CHECK(!jsonResult.error().message.empty());

    const std::string emptyPlist = "/tmp/popterm-theme-empty.itermcolors";
    writeFile(emptyPlist,
              "<?xml version=\"1.0\"?><plist><dict></dict></plist>\n");
    auto plistResult = loadThemeFile(emptyPlist);
    CHECK(!plistResult.has_value());
    CHECK(!plistResult.error().message.empty());

    // A path that does not exist is an error with the open() message.
    const std::string missing = "/tmp/popterm-theme-does-not-exist.toml";
    std::remove(missing.c_str());
    auto missingResult = loadThemeFile(missing);
    CHECK(!missingResult.has_value());
    CHECK(contains(missingResult.error().message, "cannot open"));

    std::remove(empty.c_str());
    std::remove(garbage.c_str());
    std::remove(emptyJson.c_str());
    std::remove(emptyPlist.c_str());
}

// A dot in a directory name is not an extension; BOM must not break sniffing.
void testFormatDetection() {
    const std::string dir = "/tmp/popterm.itermcolors.dir";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    const std::string alacritty = dir + "/theme";
    writeFile(alacritty,
              "[colors.primary]\n"
              "background = \"#101010\"\n");
    const ThemeScheme scheme = loadOrFail(alacritty);
    CHECK(scheme.theme.defaultBg == Color::rgb(0x10, 0x10, 0x10));

    const std::string bomJson = dir + "/scheme";
    writeFile(bomJson,
              "\xEF\xBB\xBF"
              "{\"name\":\"BOM Scheme\",\"background\":\"#0A0B0C\"}\n");
    const ThemeScheme bom = loadOrFail(bomJson);
    CHECK(bom.name == "BOM Scheme");
    CHECK(bom.theme.defaultBg == Color::rgb(0x0A, 0x0B, 0x0C));

    std::remove(alacritty.c_str());
    std::remove(bomJson.c_str());
    std::filesystem::remove_all(dir, ec);
}

// The single colour resolver used by every consumer.
void testThemeResolve() {
    Theme theme = makeDefaultTheme();
    theme.defaultFg = Color::rgb(0x11, 0x22, 0x33);
    theme.defaultBg = Color::rgb(0x44, 0x55, 0x66);

    // Direct truecolor.
    CHECK(theme.resolve(Color::rgb(0xAB, 0xCD, 0xEF)) == 0xABCDEFu);

    // A palette entry holding truecolor.
    theme.palette[1] = Color::rgb(0x01, 0x02, 0x03);
    CHECK(theme.resolve(Color::palette(1)) == 0x010203u);

    // Default sentinels resolve to the matching theme colours.
    CHECK(theme.resolve(Color::defaultFg()) == 0x112233u);
    CHECK(theme.resolve(Color::defaultBg()) == 0x445566u);

    // A default that is itself symbolic keeps resolving.
    theme.defaultFg = Color::palette(1);
    CHECK(theme.resolve(Color::defaultFg()) == 0x010203u);
    theme.defaultFg = Color::rgb(0x11, 0x22, 0x33);

    // Nested palette: palette -> palette -> truecolor.
    theme.palette[2] = Color::palette(3);
    theme.palette[3] = Color::rgb(0x10, 0x20, 0x30);
    CHECK(theme.resolve(Color::palette(2)) == 0x102030u);

    // Palette self-cycle returns the fallback.
    theme.palette[4] = Color::palette(4);
    CHECK(theme.resolve(Color::palette(4)) == 0xFFFFFFu);
    CHECK(theme.resolve(Color::palette(4), 0x123456u) == 0x123456u);

    // Four hops resolve; a fifth is depth exhaustion.
    theme.palette[5] = Color::palette(6);
    theme.palette[6] = Color::palette(7);
    theme.palette[7] = Color::palette(8);
    theme.palette[8] = Color::rgb(0x0A, 0x0B, 0x0C);
    CHECK(theme.resolve(Color::palette(5)) == 0x0A0B0Cu);
    theme.palette[9] = Color::palette(5);
    CHECK(theme.resolve(Color::palette(9)) == 0xFFFFFFu);
    CHECK(theme.resolve(Color::palette(9), 0u) == 0u);

    // Custom fallback also covers default-sentinel runaway.
    theme.defaultBg = Color::defaultBg();
    CHECK(theme.resolve(Color::defaultBg(), 0x0u) == 0u);
}

}  // namespace

int main() {
    testPresets();
    testThemePresetAliases();
    testAlacritty();
    testAlacrittySingleQuotesAndBom();
    testAlacrittyCellSentinels();
    testWindowsTerminal();
    testWindowsTerminalSettingsJson();
    testIterm();
    testItermIntegerScale();
    testEmptyAndGarbageRejected();
    testFormatDetection();
    testThemeResolve();
    if (gFailures != 0) {
        std::fprintf(stderr, "%d theme check(s) failed\n", gFailures);
        return 1;
    }
    std::printf("theme: all checks passed\n");
    return 0;
}
