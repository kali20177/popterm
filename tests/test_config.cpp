// Config diff + in-place patching used by the settings UI.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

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

    std::ifstream in(path);
    const std::string text((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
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

}  // namespace

int main() {
    testDiff();
    testPatchFile();
    testTabsConfig();
    testThemeConfig();
    testThemeFileConfig();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all config tests passed\n");
    return EXIT_SUCCESS;
}
