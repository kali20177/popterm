// Theme presets and theme-file import (Alacritty / Windows Terminal / iTerm2).
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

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

void testPresets() {
    CHECK(themePresetCount() == 6);
    CHECK(findThemePreset("nord") == 2);
    CHECK(findThemePreset("Nord") == 2);
    CHECK(findThemePreset("  Nord  ") == 2);
    CHECK(findThemePreset("tokyo-night") == 5);
    CHECK(findThemePreset("Tokyo Night") == 5);
    CHECK(findThemePreset("nope") == -1);

    Theme theme = makeDefaultTheme();
    CHECK(matchThemePreset(theme) == 0);

    applyThemePreset(2, &theme);
    CHECK(theme.defaultBg == Color::rgb(0x2E, 0x34, 0x40));
    CHECK(theme.palette[4] == Color::rgb(0x81, 0xA1, 0xC1));
    CHECK(matchThemePreset(theme) == 2);

    theme.palette[3] = Color::rgb(0x01, 0x02, 0x03);
    CHECK(matchThemePreset(theme) == -1);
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

    ThemeScheme scheme;
    std::string err;
    const bool ok = loadThemeFile(path, &scheme, &err);
    CHECK(ok);
    if (!ok) std::fprintf(stderr, "alacritty: %s\n", err.c_str());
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
    ThemeScheme scheme;
    std::string err;
    const bool ok = loadThemeFile(path, &scheme, &err);
    CHECK(ok);
    if (!ok) std::fprintf(stderr, "literal: %s\n", err.c_str());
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
    ThemeScheme scheme;
    std::string err;
    CHECK(loadThemeFile(path, &scheme, &err));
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
    ThemeScheme scheme;
    std::string err;
    const bool ok = loadThemeFile(path, &scheme, &err);
    CHECK(ok);
    if (!ok) std::fprintf(stderr, "wt: %s\n", err.c_str());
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

    ThemeScheme scheme;
    std::string err;
    CHECK(loadThemeFile(path, "Second", &scheme, &err));
    CHECK(scheme.name == "Second");  // the scheme name, not the profile name
    CHECK(scheme.theme.defaultBg == Color::rgb(0x22, 0x22, 0x22));
    CHECK(scheme.theme.defaultFg == Color::rgb(0xDD, 0xDD, 0xDD));
    CHECK(scheme.theme.palette[1] == Color::rgb(0x00, 0xFF, 0x00));

    // Selector matching is case-insensitive.
    ThemeScheme lower;
    CHECK(loadThemeFile(path, "second", &lower, &err));
    CHECK(lower.name == "Second");
    CHECK(lower.theme.defaultBg == Color::rgb(0x22, 0x22, 0x22));

    // Several schemes without a selector: fail and list the names.
    ThemeScheme ambiguous;
    CHECK(!loadThemeFile(path, &ambiguous, &err));
    CHECK(contains(err, "First"));
    CHECK(contains(err, "Second"));
    CHECK(contains(err, "--scheme"));

    // Unknown selector.
    std::string missingErr;
    CHECK(!loadThemeFile(path, "Nope", &ambiguous, &missingErr));
    CHECK(contains(missingErr, "Nope"));
    CHECK(contains(missingErr, "First"));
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
    ThemeScheme scheme;
    std::string err;
    const bool ok = loadThemeFile(path, &scheme, &err);
    CHECK(ok);
    if (!ok) std::fprintf(stderr, "iterm: %s\n", err.c_str());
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
    ThemeScheme scheme;
    std::string err;
    CHECK(loadThemeFile(path, &scheme, &err));
    CHECK(scheme.theme.palette[1] == Color::rgb(0x00, 0xFF, 0x00));
    CHECK(scheme.theme.palette[2] == Color::rgb(0x80, 0x00, 0xFF));
    std::remove(path.c_str());
}

void testEmptyAndGarbageRejected() {
    const std::string empty = "/tmp/popterm-theme-empty.toml";
    writeFile(empty, "");
    ThemeScheme scheme;
    std::string err;
    CHECK(!loadThemeFile(empty, &scheme, &err));
    CHECK(!err.empty());

    const std::string garbage = "/tmp/popterm-theme-garbage.toml";
    writeFile(garbage, "this is not a theme at all\n");
    std::string garbageErr;
    CHECK(!loadThemeFile(garbage, &scheme, &garbageErr));
    CHECK(contains(garbageErr, "no recognised colours"));

    const std::string emptyJson = "/tmp/popterm-theme-empty.json";
    writeFile(emptyJson, "{}\n");
    std::string jsonErr;
    CHECK(!loadThemeFile(emptyJson, &scheme, &jsonErr));
    CHECK(!jsonErr.empty());

    const std::string emptyPlist = "/tmp/popterm-theme-empty.itermcolors";
    writeFile(emptyPlist,
              "<?xml version=\"1.0\"?><plist><dict></dict></plist>\n");
    std::string plistErr;
    CHECK(!loadThemeFile(emptyPlist, &scheme, &plistErr));
    CHECK(!plistErr.empty());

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
    ThemeScheme scheme;
    std::string err;
    CHECK(loadThemeFile(alacritty, &scheme, &err));
    CHECK(scheme.theme.defaultBg == Color::rgb(0x10, 0x10, 0x10));

    const std::string bomJson = dir + "/scheme";
    writeFile(bomJson,
              "\xEF\xBB\xBF"
              "{\"name\":\"BOM Scheme\",\"background\":\"#0A0B0C\"}\n");
    ThemeScheme bom;
    std::string bomErr;
    CHECK(loadThemeFile(bomJson, &bom, &bomErr));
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
