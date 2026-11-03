// Theme presets and theme-file import (Alacritty / Windows Terminal / iTerm2).
#include <cstdio>
#include <cstdlib>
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

void writeFile(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary);
    out << text;
}

void testPresets() {
    CHECK(themePresetCount() == 6);
    CHECK(findThemePreset("nord") == 2);
    CHECK(findThemePreset("Nord") == 2);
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

void testAlacrittyCellSentinels() {
    const std::string path = "/tmp/popterm-theme-cells.toml";
    writeFile(path,
              "[colors.primary]\n"
              "background = \"#202020\"\n"
              "foreground = \"#dddddd\"\n"
              "[colors.normal]\n"
              "black = \"CellBackground\"\n");
    ThemeScheme scheme;
    std::string err;
    CHECK(loadThemeFile(path, &scheme, &err));
    CHECK(scheme.theme.palette[0] == Color::rgb(0x20, 0x20, 0x20));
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

}  // namespace

int main() {
    testPresets();
    testAlacritty();
    testAlacrittyCellSentinels();
    testWindowsTerminal();
    testIterm();
    if (gFailures != 0) {
        std::fprintf(stderr, "%d theme check(s) failed\n", gFailures);
        return 1;
    }
    std::printf("theme: all checks passed\n");
    return 0;
}
