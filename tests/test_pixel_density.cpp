// Pixel-density stabilization. Fractional-scale compositors report a
// pixels-per-point ratio that wobbles with integer window sizes: on a 125%
// display 900x600 points is exactly 1.25, but 898x584 points is 1.250557.
// Treating that as a display change re-rasterises the whole font atlas.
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
    testSummonSequenceRebuildsOnce();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
