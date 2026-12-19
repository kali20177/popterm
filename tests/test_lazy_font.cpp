// Terminal font lazy-loading tests: startup opens only the primary face and
// one language-selected CJK face, fallbacks open on first missing glyph and
// are cached, same-file faces share one read-only mapping, and missing fonts
// fall back with clear logs.
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "core/Log.h"
#include "render/FontProvider.h"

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

void logCheck(bool ok, int line, const char* expr) {
    if (ok) return;
    std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, line, expr);
    ++gFailures;
}

bool captureStderr(const std::function<void()>& fn, std::string* out) {
    out->clear();
    std::fflush(stderr);
    FILE* tmp = std::tmpfile();
    if (!tmp) return false;
    const int saved = ::dup(STDERR_FILENO);
    if (saved < 0) {
        std::fclose(tmp);
        return false;
    }
    if (::dup2(::fileno(tmp), STDERR_FILENO) < 0) {
        ::close(saved);
        std::fclose(tmp);
        return false;
    }
    fn();
    std::fflush(stderr);
    ::dup2(saved, STDERR_FILENO);
    ::close(saved);
    std::rewind(tmp);
    char buffer[1024];
    size_t n = 0;
    while ((n = std::fread(buffer, 1, sizeof(buffer), tmp)) > 0) {
        out->append(buffer, n);
    }
    std::fclose(tmp);
    return true;
}

bool hasVisiblePixel(const GlyphBitmap& glyph) {
    if (glyph.color) {
        for (size_t i = 3; i < glyph.rgba.size(); i += 4) {
            if (glyph.rgba[i] > 0) return true;
        }
        return false;
    }
    for (uint8_t p : glyph.pixels) {
        if (p > 0) return true;
    }
    return false;
}

int inkSum(const GlyphBitmap& glyph) {
    int sum = 0;
    for (uint8_t p : glyph.pixels) sum += p;
    return sum;
}

size_t countOccurrences(const std::string& text, const std::string& needle) {
    if (needle.empty()) return 0;
    size_t count = 0;
    size_t pos = 0;
    while ((pos = text.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

int loadedFacesFromLog(const std::string& log) {
    const size_t marker = log.find(" loaded faces,");
    if (marker == std::string::npos) return -1;
    size_t start = marker;
    while (start > 0 &&
           std::isdigit(static_cast<unsigned char>(log[start - 1]))) {
        --start;
    }
    if (start == marker) return -1;
    return std::atoi(log.substr(start, marker - start).c_str());
}

bool initFont(FontProvider& font, const FontSpec& spec, std::string* log) {
    Result<void> result = fail("not run");
    if (!captureStderr([&] { result = font.init(spec); }, log)) return false;
    if (!result) {
        std::fprintf(stderr, "font init failed: %s\n",
                     result.error().message.c_str());
        return false;
    }
    return true;
}

void testStartupIsLazyAndStylesAreCorrect() {
    logSetLevel(3);
    FontSpec spec;
    spec.px = 14;
    spec.language = "zh";

    FontProvider font;
    std::string startupLog;
    if (!initFont(font, spec, &startupLog)) {
        ++gFailures;
        return;
    }

    const int loaded = loadedFacesFromLog(startupLog);
    if (loaded < 0) {
        std::fprintf(stderr, "startup summary missing loaded-face count:\n%s\n",
                     startupLog.c_str());
        ++gFailures;
    } else {
        // Primary face plus at most the one language-selected CJK face.
        logCheck(loaded >= 1 && loaded <= 2, __LINE__,
                 "loaded <= 2 at startup");
    }
    logCheck(startupLog.find("Emoji") == std::string::npos, __LINE__,
             "no colour emoji at startup");
    logCheck(startupLog.find("Symbola") == std::string::npos, __LINE__,
             "no symbol fallback at startup");
    logCheck(startupLog.find("DejaVuSans.ttf") == std::string::npos, __LINE__,
             "no fallback sans at startup");
    logCheck(startupLog.find("Nerd Font") == std::string::npos, __LINE__,
             "no Nerd Font scan at startup");

    GlyphBitmap plain;
    CHECK(font.rasterize('M', 0, font.cellWidth(), font.cellHeight(), &plain));
    CHECK(hasVisiblePixel(plain));

    // Bold uses a designed face loaded on first bold request (or synthesises
    // it when none exists), never at startup.
    GlyphBitmap bold;
    std::string boldLog;
    bool boldOk = false;
    CHECK(captureStderr(
        [&] {
            boldOk = font.rasterize('M', 1, font.cellWidth(),
                                    font.cellHeight(), &bold);
        },
        &boldLog));
    CHECK(boldOk);
    CHECK(hasVisiblePixel(bold));
    CHECK(inkSum(bold) > inkSum(plain));
    logCheck(boldLog.find("font: loaded face") != std::string::npos, __LINE__,
             "bold face loaded lazily");

    GlyphBitmap italic;
    std::string italicLog;
    bool italicOk = false;
    CHECK(captureStderr(
        [&] {
            italicOk = font.rasterize('M', 2, font.cellWidth(),
                                      font.cellHeight(), &italic);
        },
        &italicLog));
    CHECK(italicOk);
    CHECK(hasVisiblePixel(italic));
    CHECK(italic.pixels != plain.pixels);

    // Combining marks and (with HarfBuzz) shaped clusters still work after
    // the lazy change.
    if (font.hasGlyph(0x0301)) {
        GlyphBitmap mark;
        CHECK(font.rasterize(0x0301, 0, font.cellWidth(), font.cellHeight(),
                             &mark));
        CHECK(hasVisiblePixel(mark));
        if (FontProvider::shapingAvailable()) {
            const std::array<uint32_t, 2> cluster{'e', 0x0301};
            std::vector<ShapedGlyph> shaped;
            CHECK(font.shapeCluster(cluster, 0, &shaped));
            bool any = false;
            for (const ShapedGlyph& glyph : shaped) {
                if (glyph.glyph != 0) any = true;
            }
            CHECK(any);
        }
    } else {
        std::printf("skip: no combining acute glyph\n");
    }
}

void testEmojiAndFallbackLoadOnDemand() {
    logSetLevel(3);
    FontSpec spec;
    spec.px = 14;
    spec.language = "zh";
    FontProvider font;
    std::string startupLog;
    if (!initFont(font, spec, &startupLog)) {
        ++gFailures;
        return;
    }

    std::string lazyLog;
    bool hasEmoji = false;
    bool emojiOk = false;
    GlyphBitmap emoji;
    CHECK(captureStderr(
        [&] {
            hasEmoji = font.hasGlyph(0x1F600);
            if (hasEmoji) {
                emojiOk = font.rasterize(0x1F600, 0, font.cellWidth() * 2,
                                         font.ascent(), &emoji);
            }
        },
        &lazyLog));
    if (!hasEmoji) {
        std::printf("skip: no colour emoji font installed\n");
        return;
    }
    CHECK(emojiOk);
    CHECK(emoji.color);
    CHECK(hasVisiblePixel(emoji));
    CHECK(emoji.rgba.size() ==
          static_cast<size_t>(emoji.w) * emoji.h * 4u);
    const size_t loaded = countOccurrences(lazyLog, "font: loaded face");
    logCheck(loaded == 1, __LINE__, "only the emoji face loads lazily");
    logCheck(lazyLog.find("NotoSansCJK") == std::string::npos ||
                 lazyLog.find("font: loaded face 0 'Noto") ==
                     std::string::npos,
             __LINE__, "no extra CJK face opened for emoji");

    std::string cachedLog;
    GlyphBitmap again;
    bool againOk = false;
    CHECK(captureStderr(
        [&] {
            againOk = font.rasterize(0x1F600, 0, font.cellWidth() * 2,
                                     font.ascent(), &again);
        },
        &cachedLog));
    CHECK(againOk);
    CHECK(again.rgba == emoji.rgba);
    CHECK(cachedLog.find("font: loaded face") == std::string::npos);
    CHECK(cachedLog.find("font: mapped") == std::string::npos);
}

void testLanguageSelectsCjkFace() {
    const std::string ttc =
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(ttc, ec) || ec) {
        std::printf("skip: Noto Sans CJK TTC not installed\n");
        return;
    }

    FontSpec zhSpec;
    zhSpec.px = 14;
    zhSpec.language = "zh";
    FontSpec enSpec = zhSpec;
    enSpec.language = "en";

    FontProvider zh;
    FontProvider en;
    std::string zhLog;
    std::string enLog;
    if (!initFont(zh, zhSpec, &zhLog) || !initFont(en, enSpec, &enLog)) {
        ++gFailures;
        return;
    }
    logCheck(zhLog.find("CJK Noto Sans CJK SC") != std::string::npos,
             __LINE__, "zh selects the SC face");
    logCheck(enLog.find("CJK Noto Sans CJK JP") != std::string::npos,
             __LINE__, "en selects the JP face");

    // Language-specific glyph forms for 骨 (U+9AA8) differ between the SC and
    // JP faces; rasterising it must land on the startup-selected face.
    if (zh.hasGlyph(0x9AA8) && en.hasGlyph(0x9AA8)) {
        GlyphBitmap zhGlyph;
        GlyphBitmap enGlyph;
        const int wide = zh.cellWidth() * 2;
        CHECK(zh.rasterize(0x9AA8, 0, wide, zh.cellHeight(), &zhGlyph));
        CHECK(en.rasterize(0x9AA8, 0, en.cellWidth() * 2, en.cellHeight(),
                           &enGlyph));
        CHECK(hasVisiblePixel(zhGlyph) && hasVisiblePixel(enGlyph));
        logCheck(zhGlyph.pixels != enGlyph.pixels, __LINE__,
                 "SC and JP faces render different glyphs");
    } else {
        std::printf("skip: CJK TTC face lacks U+9AA8\n");
    }
}

void testSharedMappingAcrossFacesFromOneFile() {
    const std::string ttc =
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(ttc, ec) || ec) {
        std::printf("skip: Noto Sans CJK TTC not installed\n");
        return;
    }

    FontSpec spec;
    spec.px = 14;
    spec.path = ttc;
    spec.language = "zh";
    FontProvider font;
    std::string log;
    if (!initFont(font, spec, &log)) {
        ++gFailures;
        return;
    }
    const std::string mappedNeedle = "font: mapped " + ttc + " ";
    logCheck(countOccurrences(log, mappedNeedle) == 1, __LINE__,
             "one mapping per font file");
    logCheck(countOccurrences(log, "font: loaded face") == 2, __LINE__,
             "only two faces loaded at startup");
    CHECK(font.hasGlyph(0x4E2D));
}

void testMissingFontFallbackLogging() {
    logSetLevel(3);
    const std::string missingPrimary =
        "/tmp/popterm-missing-primary-" + std::to_string(::getpid()) + ".ttf";
    const std::string missingFallback =
        "/tmp/popterm-missing-fallback-" + std::to_string(::getpid()) +
        ".ttf";

    // A configured primary that cannot be opened warns and falls back to a
    // system monospace face when one exists.
    {
        FontSpec spec;
        spec.px = 14;
        spec.path = missingPrimary;
        spec.language = "zh";
        FontProvider font;
        std::string log;
        Result<void> result = fail("not run");
        CHECK(captureStderr([&] { result = font.init(spec); }, &log));
        logCheck(log.find("cannot open configured font") !=
                     std::string::npos,
                 __LINE__, "warn on unopenable configured font");
        logCheck(log.find(missingPrimary) != std::string::npos, __LINE__,
                 "message names configured path");
        if (result) {
            GlyphBitmap glyph;
            CHECK(font.rasterize('M', 0, font.cellWidth(), font.cellHeight(),
                                 &glyph));
            CHECK(hasVisiblePixel(glyph));
        } else {
            logCheck(result.error().message.find(missingPrimary) !=
                         std::string::npos,
                     __LINE__, "error names configured path");
        }
    }

    // An explicit fallback path that does not exist is logged and skipped;
    // the terminal keeps rendering.
    {
        FontSpec spec;
        spec.px = 14;
        spec.language = "zh";
        spec.fallbackPaths = {missingFallback};
        FontProvider font;
        std::string log;
        if (!initFont(font, spec, &log)) {
            ++gFailures;
            return;
        }
        logCheck(log.find("fallback font") != std::string::npos, __LINE__,
                 "warn on missing fallback");
        logCheck(log.find(missingFallback) != std::string::npos, __LINE__,
                 "warning names fallback path");
        GlyphBitmap glyph;
        CHECK(font.rasterize('M', 0, font.cellWidth(), font.cellHeight(),
                             &glyph));
        CHECK(hasVisiblePixel(glyph));

        // Missing glyphs also log once, then stay cached and quiet.
        std::string missingLog;
        bool has = true;
        CHECK(captureStderr([&] { has = font.hasGlyph(0x10FFFD); },
                            &missingLog));
        CHECK(!has);
        logCheck(missingLog.find("missing glyph U+10FFFD") !=
                     std::string::npos,
                 __LINE__, "missing glyph warning");
        std::string repeatLog;
        CHECK(captureStderr([&] { (void)font.hasGlyph(0x10FFFD); },
                            &repeatLog));
        logCheck(repeatLog.find("missing glyph") == std::string::npos,
                 __LINE__, "missing glyph warning cached");
    }
}

void testNerdFontDiscoveryIsLazyAndCached() {
    logSetLevel(3);
    std::vector<std::string> fakeFonts;
#if defined(__APPLE__)
    fakeFonts = {"/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
                 "/System/Library/Fonts/Apple Symbols.ttf"};
#else
    fakeFonts = {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                 "/usr/share/fonts/truetype/freefont/FreeSans.ttf"};
#endif
    std::string fakeFont;
    std::error_code ec;
    for (const std::string& candidate : fakeFonts) {
        if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
            fakeFont = candidate;
            break;
        }
    }
    if (fakeFont.empty()) {
        std::printf("skip: no broad-coverage font for the fake Nerd Font\n");
        return;
    }

    // Primary-only provider to pick a codepoint the primary face lacks.
    FontProvider primaryOnly;
    FontSpec primarySpec;
    primarySpec.px = 14;
    primarySpec.language = "zh";
    primarySpec.fallbackPaths = {
        "/tmp/popterm-missing-nerd-probe-" + std::to_string(::getpid()) +
        ".ttf"};
    std::string ignored;
    if (!initFont(primaryOnly, primarySpec, &ignored)) {
        ++gFailures;
        return;
    }
    FontProvider fakeProvider;
    FontSpec fakeSpec = primarySpec;
    fakeSpec.path = fakeFont;
    if (!initFont(fakeProvider, fakeSpec, &ignored)) {
        ++gFailures;
        return;
    }

    uint32_t codepoint = 0;
    for (uint32_t candidate :
         {0x10A0u, 0x0531u, 0x1200u, 0x0E01u, 0x1400u, 0x10D0u}) {
        if (fakeProvider.hasGlyph(candidate) &&
            !primaryOnly.hasGlyph(candidate)) {
            codepoint = candidate;
            break;
        }
    }
    if (codepoint == 0) {
        std::printf("skip: no codepoint unique to the fake Nerd Font\n");
        return;
    }

    const char* oldHome = std::getenv("HOME");
    const std::string savedHome = oldHome ? oldHome : "";
    std::error_code dirEc;
    const std::filesystem::path home =
        std::filesystem::temp_directory_path(dirEc) /
        ("popterm-lazy-font-" + std::to_string(::getpid()));
    std::filesystem::remove_all(home, dirEc);
    std::filesystem::path fontDir;
#if defined(__APPLE__)
    fontDir = home / "Library/Fonts";
#else
    fontDir = home / ".local/share/fonts/nested";
#endif
    std::filesystem::create_directories(fontDir, dirEc);
    const std::filesystem::path fakeNerd =
        fontDir / "FakeNerdFontMono-Regular.ttf";
    std::filesystem::create_symlink(fakeFont, fakeNerd, dirEc);
    ::setenv("HOME", home.c_str(), 1);

    FontSpec spec;
    spec.px = 14;
    spec.language = "zh";
    FontProvider font;
    std::string initLog;
    const bool initOk = initFont(font, spec, &initLog);
    std::string lazyLog;
    bool hasFakeGlyph = false;
    if (initOk) {
        CHECK(captureStderr([&] { hasFakeGlyph = font.hasGlyph(codepoint); },
                            &lazyLog));
    }
    if (savedHome.empty()) {
        ::unsetenv("HOME");
    } else {
        ::setenv("HOME", savedHome.c_str(), 1);
    }
    std::filesystem::remove_all(home, dirEc);

    if (!initOk) {
        ++gFailures;
        return;
    }
    logCheck(initLog.find("Nerd Font") == std::string::npos, __LINE__,
             "Nerd Font scan deferred past init");
    CHECK(hasFakeGlyph);
    logCheck(lazyLog.find("Nerd Font fallback") != std::string::npos,
             __LINE__, "Nerd Font discovery logged on first missing glyph");
    logCheck(lazyLog.find("FakeNerdFontMono-Regular.ttf") !=
                 std::string::npos,
             __LINE__, "discovered fake Nerd Font supplied the glyph");

    // A second request must not scan or load again.
    std::string repeatLog;
    bool again = false;
    CHECK(captureStderr([&] { again = font.hasGlyph(codepoint); },
                        &repeatLog));
    CHECK(again);
    logCheck(repeatLog.find("Nerd Font") == std::string::npos, __LINE__,
             "Nerd Font scan cached");
    logCheck(repeatLog.find("font: loaded face") == std::string::npos,
             __LINE__, "Nerd Font face cached");
}

}  // namespace

int main() {
    testStartupIsLazyAndStylesAreCorrect();
    testEmojiAndFallbackLoadOnDemand();
    testLanguageSelectsCjkFace();
    testSharedMappingAcrossFacesFromOneFile();
    testMissingFontFallbackLogging();
    testNerdFontDiscoveryIsLazyAndCached();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all lazy font tests passed\n");
    return EXIT_SUCCESS;
}
