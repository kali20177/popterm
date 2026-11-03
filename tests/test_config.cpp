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

}  // namespace

int main() {
    testDiff();
    testPatchFile();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all config tests passed\n");
    return EXIT_SUCCESS;
}
