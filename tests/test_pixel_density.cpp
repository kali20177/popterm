// Pixel-density stabilization. Fractional-scale compositors report a
// pixels-per-point ratio that wobbles with integer window sizes: on a 125%
// display 900x600 points is exactly 1.25, but 898x584 points is 1.250557.
// Treating that as a display change re-rasterises the whole font atlas.
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "core/PixelDensity.h"

using namespace pt;

namespace {

int gFailures = 0;

void expectResolution(float current, float measured, float expected,
                      bool expectedChanged, const char* what) {
    const PixelDensityUpdate got = resolvePixelDensity(current, measured);
    if (got.changed != expectedChanged ||
        std::fabs(got.density - expected) > 1e-6f) {
        std::fprintf(stderr,
                     "%s: resolvePixelDensity(%.6f, %.6f) = {%.6f, %s}, "
                     "expected {%.6f, %s}\n",
                     what, static_cast<double>(current),
                     static_cast<double>(measured),
                     static_cast<double>(got.density),
                     got.changed ? "changed" : "steady",
                     static_cast<double>(expected),
                     expectedChanged ? "changed" : "steady");
        ++gFailures;
    }
}

void testFirstMeasurement() {
    expectResolution(1.0f, 1.25f, 1.25f, true, "first 125% measurement");
    expectResolution(1.0f, 1.75f, 1.75f, true, "first 175% measurement");
    expectResolution(1.0f, 2.0f, 2.0f, true, "first 200% measurement");
    expectResolution(1.0f, 1.0f, 1.0f, false, "first 100% measurement");
}

void testFractionalRoundingIsSteady() {
    // Measured on a 125% GNOME Wayland session: 898 points / 1123 pixels is
    // 1.250557, while 900 points / 1125 pixels is exactly 1.25. Same display.
    expectResolution(1.25f, 1.250557f, 1.25f, false, "odd width at 125%");
    expectResolution(1.25f, 1.249444f, 1.25f, false, "even width at 125%");
    expectResolution(1.5f, 1.502f, 1.5f, false, "rounding at 150%");
    expectResolution(1.75f, 1.7505f, 1.75f, false, "rounding at 175%");
    expectResolution(2.0f, 1.998f, 2.0f, false, "rounding at 200%");
}

void testRealScaleChanges() {
    expectResolution(1.0f, 1.25f, 1.25f, true, "100% to 125%");
    expectResolution(1.0f, 1.75f, 1.75f, true, "100% to 175%");
    expectResolution(1.25f, 1.5f, 1.5f, true, "125% to 150%");
    expectResolution(1.5f, 1.0f, 1.0f, true, "150% back to 100%");
    expectResolution(1.75f, 1.5f, 1.5f, true, "175% to 150%");
    expectResolution(1.75f, 2.0f, 2.0f, true, "175% to 200%");
    expectResolution(1.0f, 2.0f, 2.0f, true, "100% to 200%");
    expectResolution(1.25f, 1.333333f, 1.333333f, true, "125% to 133%");
}

void testStoresMeasurementWithoutRounding() {
    // The tolerance absorbs jitter; the stored raster scale stays exact so a
    // 133% display is not rasterised at 1.33 instead of 1.3333.
    expectResolution(1.0f, 1.250557f, 1.250557f, true, "first noisy 125%");
    expectResolution(1.0f, 1.333333f, 1.333333f, true, "first 133%");
}

void testClampAndInvalid() {
    expectResolution(2.0f, 0.0f, 1.0f, true, "zero falls back to 1x");
    expectResolution(2.0f, -1.0f, 1.0f, true, "negative falls back to 1x");
    expectResolution(2.0f, NAN, 1.0f, true, "NaN falls back to 1x");
    expectResolution(2.0f, 0.5f, 1.0f, true, "below 1x clamps to 1x");
    expectResolution(1.0f, 0.5f, 1.0f, false, "below 1x at 1x is steady");
    expectResolution(1.0f, 8.0f, 4.0f, true, "above 4x clamps to 4x");
    expectResolution(4.0f, 8.0f, 4.0f, false, "already at 4x");
}

void testToleranceBoundary() {
    expectResolution(1.25f, 1.26f, 1.25f, false, "0.01 drift");
    expectResolution(1.25f, 1.27f, 1.25f, false, "0.02 drift");
    expectResolution(1.25f, 1.28f, 1.28f, true, "over tolerance");
}

void expectRatio(int points, int pixels, float expected, const char* what) {
    const float got = pixelsPerPoint(points, pixels);
    if (std::fabs(got - expected) > 1e-6f) {
        std::fprintf(stderr,
                     "%s: pixelsPerPoint(%d, %d) = %.6f, expected %.6f\n",
                     what, points, pixels, static_cast<double>(got),
                     static_cast<double>(expected));
        ++gFailures;
    }
}

void testPixelsPerPoint() {
    expectRatio(900, 1125, 1.25f, "125% width");
    expectRatio(898, 1123, 1.250557f, "125% odd width");
    expectRatio(960, 960, 1.0f, "100%");
    // A missing measurement is 1x, not zero: the caller must never set a
    // zero render scale.
    expectRatio(0, 1125, 1.0f, "missing points");
    expectRatio(900, 0, 1.0f, "missing pixels");
    expectRatio(0, 0, 1.0f, "missing both");
}

void expectSnap(float logical, float scale, float expected, const char* what) {
    const float got = snapToPixelGrid(logical, scale);
    if (std::fabs(got - expected) > 1e-5f) {
        std::fprintf(stderr,
                     "%s: snapToPixelGrid(%.4f, %.4f) = %.6f, expected "
                     "%.6f\n",
                     what, static_cast<double>(logical),
                     static_cast<double>(scale), static_cast<double>(got),
                     static_cast<double>(expected));
        ++gFailures;
    }
}

void testSnapToPixelGrid() {
    // 1.25x backing pixels are 0.8 pt wide: 10.2 pt = 12.75 px snaps to 13 px
    // = 10.4 pt, while a coordinate already on the grid stays put.
    expectSnap(10.2f, 1.25f, 10.4f, "125% rounds up");
    expectSnap(10.4f, 1.25f, 10.4f, "125% already aligned");
    expectSnap(10.3f, 1.5f, 10.0f, "150% rounds down");
    expectSnap(-10.2f, 1.25f, -10.4f, "negative coordinate");
    // Integer scales have a 1:1 grid; an invalid scale leaves the value alone.
    expectSnap(5.0f, 1.0f, 5.0f, "100%");
    expectSnap(7.3f, 0.0f, 7.3f, "zero scale fallback");
    expectSnap(7.3f, NAN, 7.3f, "NaN scale fallback");
}

void expectSpan(float length, float scale, float minPixels, float expected,
                const char* what) {
    const float got = snapSpanToPixelGrid(length, scale, minPixels);
    if (std::fabs(got - expected) > 1e-5f) {
        std::fprintf(stderr,
                     "%s: snapSpanToPixelGrid(%.4f, %.4f, %.1f) = %.6f, "
                     "expected %.6f\n",
                     what, static_cast<double>(length),
                     static_cast<double>(scale),
                     static_cast<double>(minPixels),
                     static_cast<double>(got),
                     static_cast<double>(expected));
        ++gFailures;
    }
}

void testSnapSpanToPixelGrid() {
    // A 9-pixel bitmap is 7.2 pt at 1.25x and stays 7.2 pt; snapping the
    // extent as a length keeps that physical width instead of letting the
    // left and right corners round independently.
    expectSpan(7.2f, 1.25f, 1.0f, 7.2f, "125% exact glyph width");
    expectSpan(8.1f, 1.25f, 1.0f, 8.0f, "125% rounds 10.125px to 10px");
    expectSpan(0.2f, 1.25f, 1.0f, 0.8f, "1px minimum");
    expectSpan(0.0f, 1.25f, 1.0f, 0.0f, "zero stays zero");
    expectSpan(8.0f, 1.0f, 1.0f, 8.0f, "100% integer");
    expectSpan(9.0f, 2.0f, 1.0f, 9.0f, "200% integer");
    expectSpan(5.5f, 0.0f, 1.0f, 5.5f, "zero scale disabled");
    expectSpan(5.5f, NAN, 1.0f, 5.5f, "NaN scale disabled");
}

void testPixelSnapGridBoundaries() {
    const PixelSnap snap{1.25f, 1.25f};
    const int origin = 3;
    const int cell = 7;
    const int count = 9;
    float previousRight = snap.gridX(origin, cell, 0);
    for (int i = 0; i < count; ++i) {
        const float left = snap.gridX(origin, cell, i);
        const float right = snap.gridX(origin, cell, i + 1);
        if (std::fabs(left - previousRight) > 1e-5f || !(right > left)) {
            std::fprintf(stderr,
                         "grid boundary %d: left %.5f previous right %.5f "
                         "right %.5f\n",
                         i, static_cast<double>(left),
                         static_cast<double>(previousRight),
                         static_cast<double>(right));
            ++gFailures;
        }
        const float width = snap.gridWidth(origin, cell, i, 1);
        if (std::fabs((left + width) - right) > 1e-5f) {
            std::fprintf(stderr,
                         "grid width %d: left %.5f + width %.5f != right "
                         "%.5f\n",
                         i, static_cast<double>(left),
                         static_cast<double>(width),
                         static_cast<double>(right));
            ++gFailures;
        }
        const float pixelLeft = left * 1.25f;
        const float pixelRight = right * 1.25f;
        if (std::fabs(pixelLeft - std::round(pixelLeft)) > 1e-4f ||
            std::fabs(pixelRight - std::round(pixelRight)) > 1e-4f) {
            std::fprintf(stderr,
                         "grid boundary %d not on backing pixels: %.4f..%.4f px\n",
                         i, static_cast<double>(pixelLeft),
                         static_cast<double>(pixelRight));
            ++gFailures;
        }
        previousRight = right;
    }

    // Disabled snapping and integer scales keep the raw logical boundaries.
    const PixelSnap disabled{};
    const PixelSnap twice{2.0f, 2.0f};
    for (int i = 0; i <= count; ++i) {
        const float raw = static_cast<float>(origin + i * cell);
        if (snapToPixelGrid(raw, 0.0f) != disabled.gridX(origin, cell, i) ||
            disabled.gridX(origin, cell, i) != raw ||
            twice.gridX(origin, cell, i) != raw) {
            std::fprintf(stderr,
                         "grid boundary %d changed at disabled/2x scale\n", i);
            ++gFailures;
        }
    }
}

void expectStableSequence(float scale, const int* widths, size_t count,
                          const char* what) {
    StablePixelDensity stable;
    int changes = 0;
    for (size_t i = 0; i < count; ++i) {
        const int points = widths[i];
        const int pixels = static_cast<int>(
            std::lround(static_cast<double>(points) * scale));
        if (stable.update(pixelsPerPoint(points, pixels))) ++changes;
    }
    if (changes != 1 || std::fabs(stable.density - scale) > 1e-4f) {
        std::fprintf(stderr,
                     "%s: %d change(s), final density %.6f, expected 1 "
                     "change at %.3f\n",
                     what, changes, static_cast<double>(stable.density),
                     static_cast<double>(scale));
        ++gFailures;
    }
}

void testStableDensityAcrossWindowSizes() {
    // Integer window sizes on each fractional display produce slightly
    // different pixels/points ratios (SDL rounds the backing store to whole
    // pixels). The settings font density must settle once and stay put while
    // the user resizes or moves the window on the same display.
    const int widths[] = {900, 898, 899, 901, 902, 897, 900};
    expectStableSequence(1.25f, widths, std::size(widths),
                         "125% resize sequence");
    expectStableSequence(1.5f, widths, std::size(widths),
                         "150% resize sequence");
    expectStableSequence(2.0f, widths, std::size(widths),
                         "200% resize sequence");

    // A real display change still updates the density once.
    StablePixelDensity stable;
    int changes = 0;
    if (stable.update(1.25f)) ++changes;
    if (stable.update(1.250557f)) ++changes;
    if (stable.update(1.5f)) ++changes;
    if (stable.update(1.500556f)) ++changes;
    if (changes != 2 || std::fabs(stable.density - 1.5f) > 1e-6f) {
        std::fprintf(stderr,
                     "scale change: %d change(s), final density %.6f; "
                     "expected 2 changes and 1.5\n",
                     changes, static_cast<double>(stable.density));
        ++gFailures;
    }
}

void testSummonSequenceRebuildsOnce() {
    // The ratios a 900x600 popup can report while it settles on a 125%
    // compositor. The atlas must be rebuilt once, at startup, not per frame.
    float density = 1.0f;
    int changes = 0;
    const float ratios[] = {1.25f, 1.250557f, 1.249444f, 1.250557f, 1.25f};
    for (const float ratio : ratios) {
        const PixelDensityUpdate update = resolvePixelDensity(density, ratio);
        if (update.changed) {
            ++changes;
            density = update.density;
        }
    }
    if (changes != 1 || std::fabs(density - 1.25f) > 1e-6f) {
        std::fprintf(stderr,
                     "summon sequence: %d change(s), final density %.6f; "
                     "expected 1 change and 1.25\n",
                     changes, static_cast<double>(density));
        ++gFailures;
    }
}

}  // namespace

int main() {
    testFirstMeasurement();
    testFractionalRoundingIsSteady();
    testRealScaleChanges();
    testStoresMeasurementWithoutRounding();
    testClampAndInvalid();
    testToleranceBoundary();
    testPixelsPerPoint();
    testSnapToPixelGrid();
    testSnapSpanToPixelGrid();
    testPixelSnapGridBoundaries();
    testStableDensityAcrossWindowSizes();
    testSummonSequenceRebuildsOnce();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
