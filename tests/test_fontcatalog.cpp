// Font-family grouping for the settings dropdown.
//
// The dropdown must show one row per family, never one per style file and
// never an extension: the rasterizer already loads Bold/Italic faces next to
// the selected file.
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "app/FontCatalog.h"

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

void checkName(const std::string& path, const std::string& expected) {
    const std::string got = fontFamilyName(path);
    if (got != expected) {
        std::fprintf(stderr, "%s: family '%s', expected '%s'\n",
                     path.c_str(), got.c_str(), expected.c_str());
        ++gFailures;
    }
}

void checkFamily(const FontFamily& family, const std::string& name,
                 const std::string& path) {
    if (family.family != name || family.path != path) {
        std::fprintf(stderr, "family '%s' -> %s, expected '%s' -> %s\n",
                     family.family.c_str(), family.path.c_str(),
                     name.c_str(), path.c_str());
        ++gFailures;
    }
}

// Repeated calls reuse one directory scan; a fresh catalog sees later changes.
void testCatalogCachesScan() {
    namespace fs = std::filesystem;
    char dirTemplate[] = "/tmp/popterm-fontcatalog-XXXXXX";
    const char* dir = ::mkdtemp(dirTemplate);
    CHECK(dir != nullptr);
    if (!dir) return;
    const fs::path root(dir);

    std::ofstream(root / "Alpha-Regular.otf").put('a');
    FontCatalog catalog({root.string()});
    const std::vector<FontFamily>& first = catalog.families();
    CHECK(first.size() == 1);
    if (first.size() == 1) {
        checkFamily(first[0], "Alpha", (root / "Alpha-Regular.otf").string());
    }

    // A file added after the first scan is not picked up by the same catalog.
    std::ofstream(root / "Beta-Bold.ttf").put('b');
    const std::vector<FontFamily>& cached = catalog.families();
    CHECK(cached.size() == 1);
    if (cached.size() == 1) {
        checkFamily(cached[0], "Alpha",
                    (root / "Alpha-Regular.otf").string());
    }

    // A fresh catalog performs a new scan and sees both families.
    FontCatalog fresh({root.string()});
    const std::vector<FontFamily>& rescanned = fresh.families();
    CHECK(rescanned.size() == 2);
    if (rescanned.size() == 2) {
        checkFamily(rescanned[0], "Alpha",
                    (root / "Alpha-Regular.otf").string());
        checkFamily(rescanned[1], "Beta",
                    (root / "Beta-Bold.ttf").string());
    }

    std::error_code ec;
    fs::remove_all(root, ec);
}

}  // namespace

int main() {
    // Style suffixes and the extension never survive; separators normalise to
    // single spaces.
    checkName("DejaVuSansMono-BoldOblique.otf", "DejaVuSansMono");
    checkName("/System/Library/Fonts/Menlo.ttc", "Menlo");
    checkName("CodeNewRomanNerdFont-Regular.otf", "CodeNewRomanNerdFont");
    checkName("CodeNewRomanNerdFontMono-Italic.otf",
              "CodeNewRomanNerdFontMono");
    checkName("Arial Bold Italic.ttf", "Arial");
    checkName("Helvetica Neue Bold.ttf", "Helvetica Neue");
    checkName("Foo-SemiBoldItalic.ttf", "Foo");
    checkName("Foo-700.otf", "Foo");
    checkName("NotoSansCJK-Regular.ttc", "NotoSansCJK");
    checkName("Andale Mono.ttf", "Andale Mono");
    checkName("JetBrainsMonoNerdFontMono-Regular.ttf",
              "JetBrainsMonoNerdFontMono");
    // "Roman" is a family word, not a style.
    checkName("Times New Roman.ttf", "Times New Roman");
    checkName("Times New Roman Bold.ttf", "Times New Roman");

    // One row per family; the regular file represents it.
    {
        const std::vector<FontFamily> families = groupFontFamilies(
            {"/f/Foo-Bold.otf", "/f/Foo-Italic.otf", "/f/Foo-Regular.otf",
             "/f/Bar.ttf"});
        CHECK(families.size() == 2);
        checkFamily(families[0], "Bar", "/f/Bar.ttf");
        checkFamily(families[1], "Foo", "/f/Foo-Regular.otf");
    }

    // Without a regular file, the closest weight wins over bold/italic.
    {
        const std::vector<FontFamily> families =
            groupFontFamilies({"/f/Foo-Bold.otf", "/f/Foo-Light.otf"});
        CHECK(families.size() == 1);
        checkFamily(families[0], "Foo", "/f/Foo-Light.otf");
    }

    // The Nerd Font width variants are separate families; each keeps its
    // regular file instead of listing Bold/Italic/Regular siblings.
    {
        const std::vector<FontFamily> families = groupFontFamilies(
            {"/f/CodeNewRomanNerdFont-Bold.otf",
             "/f/CodeNewRomanNerdFont-Regular.otf",
             "/f/CodeNewRomanNerdFontMono-Bold.otf",
             "/f/CodeNewRomanNerdFontMono-Regular.otf",
             "/f/CodeNewRomanNerdFontPropo-Bold.otf",
             "/f/CodeNewRomanNerdFontPropo-Regular.otf"});
        CHECK(families.size() == 3);
        checkFamily(families[0], "CodeNewRomanNerdFont",
                    "/f/CodeNewRomanNerdFont-Regular.otf");
        checkFamily(families[1], "CodeNewRomanNerdFontMono",
                    "/f/CodeNewRomanNerdFontMono-Regular.otf");
        checkFamily(families[2], "CodeNewRomanNerdFontPropo",
                    "/f/CodeNewRomanNerdFontPropo-Regular.otf");
    }

    // Duplicate paths collapse into the same family row.
    {
        const std::vector<FontFamily> families = groupFontFamilies(
            {"/f/Foo-Regular.otf", "/f/Foo-Regular.otf"});
        CHECK(families.size() == 1);
        checkFamily(families[0], "Foo", "/f/Foo-Regular.otf");
    }

    // No extension leaks into the display name.
    {
        const std::vector<FontFamily> families =
            groupFontFamilies({"/f/Foo-Regular.otf", "/f/Bar.ttc"});
        for (const FontFamily& family : families) {
            CHECK(family.family.find('.') == std::string::npos);
        }
    }

    testCatalogCachesScan();

    return gFailures == 0 ? 0 : 1;
}
