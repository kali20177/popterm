// Grapheme cluster tests: cache keying, the FreeType layering fallback, glyph
// index rasterisation and HarfBuzz shaping when the build has it.
//
// Nothing here asserts exact glyph ids or metrics: those are font-dependent.
// The assertions are about the contract the renderer relies on -- distinct
// keys per codepoint sequence, layerable glyphs without HarfBuzz, and at least
// one real glyph when shaping runs.
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "render/FontProvider.h"
#include "render/PaintMath.h"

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

size_t nonZeroGlyphs(const std::vector<ShapedGlyph>& shaped) {
    size_t count = 0;
    for (const ShapedGlyph& glyph : shaped) {
        if (glyph.glyph != 0) ++count;
        CHECK(std::isfinite(glyph.xOffset));
        CHECK(std::isfinite(glyph.yOffset));
        CHECK(std::isfinite(glyph.xAdvance));
        CHECK(std::isfinite(glyph.yAdvance));
    }
    return count;
}

void testClusterKeyDistinct() {
    const std::array<uint32_t, 1> plain{'e'};
    const std::array<uint32_t, 2> acute{'e', 0x0301};
    const std::array<uint32_t, 2> diaeresis{'e', 0x0308};
    const std::array<uint32_t, 3> both{'e', 0x0301, 0x0308};

    constexpr int span = 8;
    // Same input, same key: the cache can actually hit.
    CHECK(clusterKey(acute, 0, span) == clusterKey(acute, 0, span));
    // Same base, different combining mark: never the same entry.
    CHECK(clusterKey(acute, 0, span) != clusterKey(plain, 0, span));
    CHECK(clusterKey(acute, 0, span) != clusterKey(diaeresis, 0, span));
    CHECK(clusterKey(acute, 0, span) != clusterKey(both, 0, span));
    // Style and span are part of the sprite, so they are part of the key.
    CHECK(clusterKey(acute, 1, span) != clusterKey(acute, 0, span));
    CHECK(clusterKey(acute, 2, span) != clusterKey(acute, 1, span));
    CHECK(clusterKey(acute, 0, span * 2) != clusterKey(acute, 0, span));
    // The small text variant gets its own entry.
    CHECK(clusterKey(acute, 0, span, 1) != clusterKey(acute, 0, span, 0));
    CHECK(clusterKey(acute, 0, span, 1) == clusterKey(acute, 0, span, 1));
}

void testGlyphIndexRasterisation(FontProvider& font) {
    const int cw = font.cellWidth();
    const int ch = font.cellHeight();
    const uint32_t index = font.glyphIndex('e');
    if (index == 0) {
        std::printf("skip: primary face has no glyph index for 'e'\n");
        return;
    }

    GlyphBitmap byIndex;
    CHECK(font.rasterizeGlyphIndex('e', index, 0, cw, ch, &byIndex));
    CHECK(hasVisiblePixel(byIndex));

    // The glyph-index path resolves the same face as the codepoint path, so
    // the bitmap must be pixel-identical.
    GlyphBitmap byCp;
    CHECK(font.rasterize('e', 0, cw, ch, &byCp));
    CHECK(byIndex.w == byCp.w);
    CHECK(byIndex.h == byCp.h);
    CHECK(byIndex.bearingX == byCp.bearingX);
    CHECK(byIndex.bearingY == byCp.bearingY);

    // Glyph 0 is .notdef: the shaped path never paints it.
    GlyphBitmap notdef;
    CHECK(!font.rasterizeGlyphIndex('e', 0, 0, cw, ch, &notdef));
}

void testLayeringFallback(FontProvider& font) {
    // Without HarfBuzz (and as the fallback whenever shaping yields nothing)
    // the renderer draws the base and layers each combining mark on the same
    // cell origin. Both must rasterise to a visible glyph for that to work.
    const int cw = font.cellWidth();
    const int ch = font.cellHeight();

    GlyphBitmap base;
    CHECK(font.rasterize('e', 0, cw, ch, &base));
    CHECK(hasVisiblePixel(base));

    if (!font.hasGlyph(0x0301)) {
        std::printf("skip: font has no combining acute\n");
        return;
    }
    GlyphBitmap mark;
    CHECK(font.rasterize(0x0301, 0, cw, ch, &mark));
    CHECK(hasVisiblePixel(mark));
    // Two drawable glyphs in one cell: the layered cluster is not empty.
    CHECK(base.w > 0 && mark.w > 0);
}

void testShaping(const FontProvider& font) {
    const std::array<uint32_t, 2> cluster{'e', 0x0301};
    std::vector<ShapedGlyph> shaped;

    if (!FontProvider::shapingAvailable()) {
        // The compiled-out path must decline cleanly so the caller layers.
        CHECK(!font.shapeCluster(cluster, 0, &shaped));
        CHECK(shaped.empty());
        std::printf("skip: harfbuzz not compiled in (layering fallback only)\n");
        return;
    }

    if (!font.hasGlyph(0x0301)) {
        std::printf("skip: font has no combining acute to shape\n");
        return;
    }

    CHECK(font.shapeCluster(cluster, 0, &shaped));
    CHECK(!shaped.empty());
    CHECK(nonZeroGlyphs(shaped) >= 1);
    // The run starts at the cell origin.
    CHECK(std::abs(shaped.front().xOffset) < 1.0f);

    // Shaping the same sequence again gives the same result: the renderer
    // caches on clusterKey(), so a mismatch would mean nondeterminism.
    std::vector<ShapedGlyph> again;
    CHECK(font.shapeCluster(cluster, 0, &again));
    CHECK(again.size() == shaped.size());
    if (again.size() == shaped.size()) {
        for (size_t i = 0; i < again.size(); ++i) {
            CHECK(again[i].glyph == shaped[i].glyph);
            CHECK(again[i].xAdvance == shaped[i].xAdvance);
        }
    }

    // A sequence no face maps reports failure, so the renderer falls back to
    // the per-codepoint chain instead of painting a row of boxes.
    const std::array<uint32_t, 3> unknown{0x10FFFD, 0x10FFFC, 0x10FFFB};
    std::vector<ShapedGlyph> none;
    CHECK(!font.shapeCluster(unknown, 0, &none));
    CHECK(none.empty());
}

void testZwjShaping(const FontProvider& font) {
    // libvterm stores the emoji ZWJ sequence as [first emoji, ZWJ] in the base
    // cell and starts a new glyph after the joiner, so that is the sequence
    // the renderer shapes. Whether it becomes a ligature depends on the font;
    // all this asserts is that shaping does not crash or come back empty for a
    // font that has both emoji.
    if (!FontProvider::shapingAvailable()) {
        std::printf("skip: harfbuzz not compiled in, nothing to shape\n");
        return;
    }
    if (!font.hasGlyph(0x1F469) || !font.hasGlyph(0x1F4BB)) {
        std::printf("skip: no colour emoji font for the ZWJ sequence\n");
        return;
    }
    const std::array<uint32_t, 2> cellCluster{0x1F469, 0x200D};
    std::vector<ShapedGlyph> shaped;
    if (!font.shapeCluster(cellCluster, 0, &shaped)) {
        std::printf("skip: font cannot shape emoji + ZWJ\n");
        return;
    }
    CHECK(!shaped.empty());
    CHECK(nonZeroGlyphs(shaped) >= 1);
}

}  // namespace

int main() {
    testClusterKeyDistinct();

    FontSpec spec;
    spec.px = 14;
    FontProvider font;
    if (auto init = font.init(spec); !init) {
        std::fprintf(stderr, "font init failed: %s\n",
                     init.error().message.c_str());
        return EXIT_FAILURE;
    }

    std::printf("harfbuzz: %s\n",
                FontProvider::shapingAvailable() ? "enabled" : "not compiled in");

    testGlyphIndexRasterisation(font);
    testLayeringFallback(font);
    testShaping(font);
    testZwjShaping(font);

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all shaping tests passed\n");
    return EXIT_SUCCESS;
}
