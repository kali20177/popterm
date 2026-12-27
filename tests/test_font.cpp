// Font-provider tests: primary metrics, fallback lookup and glyph
// rasterisation (CJK coverage and colour emoji when the platform has them).
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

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

}  // namespace

int main() {
    // Derived small text size: proportional at normal sizes, never larger
    // than the base at tiny sizes.
    CHECK(smallTextPx(14) == 12);
    CHECK(smallTextPx(20) == 17);
    CHECK(smallTextPx(1) == 1);
    CHECK(smallTextPx(0) == 0);

    FontSpec spec;
    spec.px = 14;

    FontProvider font;
    if (auto init = font.init(spec); !init) {
        std::fprintf(stderr, "font init failed: %s\n",
                     init.error().message.c_str());
        return EXIT_FAILURE;
    }

    CHECK(font.cellWidth() > 0);
    CHECK(font.cellHeight() > 0);
    CHECK(font.ascent() > 0);
    CHECK(font.pxSize() == 14);

    GlyphBitmap latin;
    CHECK(font.rasterize('M', 0, font.cellWidth(), font.cellHeight(), &latin));
    CHECK(!latin.color);
    CHECK(latin.w > 0 && latin.h > 0);
    CHECK(!latin.pixels.empty());
    CHECK(hasVisiblePixel(latin));

    // CJK: present on macOS (Hiragino/Arial Unicode) and most Linux images.
    if (font.hasGlyph(0x4F60)) {  // 你
        GlyphBitmap cjk;
        const int wide = font.cellWidth() * 2;
        CHECK(font.rasterize(0x4F60, 0, wide, font.cellHeight(), &cjk));
        CHECK(!cjk.color);
        CHECK(cjk.w > 0 && cjk.h > 0);
        CHECK(cjk.w <= wide);
        CHECK(cjk.h <= font.cellHeight());
        CHECK(hasVisiblePixel(cjk));

        // A full-width fallback glyph used in a narrow cell must be scaled.
        GlyphBitmap narrow;
        CHECK(font.rasterize(0x4F60, 0, font.cellWidth(), font.cellHeight(),
                             &narrow));
        CHECK(narrow.w <= font.cellWidth());
        CHECK(narrow.h <= font.cellHeight());
    } else {
        std::printf("skip: no CJK fallback font installed\n");
    }

    // Colour emoji (Apple Color Emoji, Noto Color Emoji).
    if (font.hasGlyph(0x1F600)) {  // 😀
        GlyphBitmap emoji;
        CHECK(font.rasterize(0x1F600, 0, font.cellWidth() * 2, font.ascent(),
                             &emoji));
        CHECK(emoji.color);
        CHECK(emoji.w > 0 && emoji.h > 0);
        CHECK(emoji.w <= font.cellWidth() * 2);
        CHECK(emoji.h <= font.ascent());
        CHECK(emoji.rgba.size() ==
              static_cast<size_t>(emoji.w) * emoji.h * 4u);
        CHECK(hasVisiblePixel(emoji));
    } else {
        std::printf("skip: no colour emoji font installed\n");
    }

    // Resizing keeps the metrics and the fallback chain usable.
    const int oldHeight = latin.h;
    CHECK(font.setSize(20));
    CHECK(font.pxSize() == 20);
    GlyphBitmap bigger;
    CHECK(font.rasterize('M', 0, font.cellWidth(), font.cellHeight(), &bigger));
    CHECK(bigger.h > oldHeight);

    if (font.hasGlyph(0x4F60)) {
        GlyphBitmap cjkBig;
        CHECK(font.rasterize(0x4F60, 0, font.cellWidth() * 2,
                             font.cellHeight(), &cjkBig));
        CHECK(hasVisiblePixel(cjkBig));
    }

    // HiDPI: glyphs are rasterised at the backing scale while the layout stays
    // in logical pixels, so the cell metrics must match the 1x face and the
    // bitmaps must come back at ~2x (device pixels).
    {
        FontSpec baseSpec;
        baseSpec.px = 14;
        FontSpec hdpiSpec;
        hdpiSpec.px = 14;
        hdpiSpec.rasterScale = 2.0f;

        FontProvider base;
        FontProvider hdpi;
        auto baseInit = base.init(baseSpec);
        auto hdpiInit = hdpi.init(hdpiSpec);
        if (baseInit && hdpiInit) {
            CHECK(hdpi.pxSize() == base.pxSize());
            // Rounded cell metrics may drift by one logical pixel.
            const int dw = hdpi.cellWidth() - base.cellWidth();
            const int dh = hdpi.cellHeight() - base.cellHeight();
            CHECK(dw >= -1 && dw <= 1);
            CHECK(dh >= -1 && dh <= 1);
            CHECK(std::abs(hdpi.ascent() - base.ascent()) < 1.0f);

            GlyphBitmap baseM;
            GlyphBitmap hdpiM;
            CHECK(base.rasterize('M', 0, base.cellWidth(),
                                 base.cellHeight(), &baseM));
            CHECK(hdpi.rasterize('M', 0, hdpi.cellWidth(),
                                 hdpi.cellHeight(), &hdpiM));
            CHECK(hdpiM.w > baseM.w);
            CHECK(hdpiM.h > baseM.h);
            // The glyph must not be shrunk to fit the same logical cell.
            CHECK(hdpiM.h <= hdpi.cellHeight() * 2);
            CHECK(hasVisiblePixel(hdpiM));
        } else {
            const std::string& error =
                baseInit ? hdpiInit.error().message : baseInit.error().message;
            std::fprintf(stderr, "2x font init failed: %s\n", error.c_str());
            ++gFailures;
        }
    }

    // Bold: use the designed bold face when the font file ships one (Menlo.ttc
    // does), otherwise fall back to a synthetic embolden. Either way the result
    // must be heavier than plain text and keep the same cell metrics.
    {
        FontSpec spec;
        spec.px = 14;
        FontProvider face;
        if (auto init = face.init(spec); init) {
            GlyphBitmap plain;
            GlyphBitmap bold;
            CHECK(face.rasterize('M', 0, face.cellWidth(), face.cellHeight(),
                                 &plain));
            CHECK(face.rasterize('M', 1, face.cellWidth(), face.cellHeight(),
                                 &bold));
            CHECK(hasVisiblePixel(plain) && hasVisiblePixel(bold));
            auto ink = [](const GlyphBitmap& g) {
                int sum = 0;
                for (uint8_t p : g.pixels) sum += p;
                return sum;
            };
            CHECK(ink(bold) > ink(plain));
            CHECK(bold.h <= face.cellHeight() * 5 / 4);
        } else {
            std::fprintf(stderr, "bold test font init failed: %s\n",
                         init.error().message.c_str());
            ++gFailures;
        }
    }

    // Nerd Font icons (Powerline/devicons/Material) come from the discovered
    // fallback chain when a patched font is installed.
    if (font.hasGlyph(0xF115)) {  // folder icon used by lsd/eza
        GlyphBitmap icon;
        CHECK(font.rasterize(0xF115, 0, font.cellWidth(), font.cellHeight(),
                             &icon));
        CHECK(hasVisiblePixel(icon));
        CHECK(icon.w <= font.cellWidth());
    } else {
        std::printf("skip: no Nerd Font installed\n");
    }

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all font tests passed\n");
    return EXIT_SUCCESS;
}
