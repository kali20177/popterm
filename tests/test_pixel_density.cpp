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
    expectResolution(1.0f, 2.0f, 2.0f, true, "first 200% measurement");
    expectResolution(1.0f, 1.0f, 1.0f, false, "first 100% measurement");
}

void testFractionalRoundingIsSteady() {
    // Measured on a 125% GNOME Wayland session: 898 points / 1123 pixels is
    // 1.250557, while 900 points / 1125 pixels is exactly 1.25. Same display.
    expectResolution(1.25f, 1.250557f, 1.25f, false, "odd width at 125%");
    expectResolution(1.25f, 1.249444f, 1.25f, false, "even width at 125%");
    expectResolution(1.5f, 1.502f, 1.5f, false, "rounding at 150%");
    expectResolution(2.0f, 1.998f, 2.0f, false, "rounding at 200%");
}

void testRealScaleChanges() {
    expectResolution(1.0f, 1.25f, 1.25f, true, "100% to 125%");
    expectResolution(1.25f, 1.5f, 1.5f, true, "125% to 150%");
    expectResolution(1.5f, 1.0f, 1.0f, true, "150% back to 100%");
    expectResolution(1.0f, 2.0f, 2.0f, true, "100% to 200%");
    expectResolution(1.25f, 1.333333f, 1.33f, true, "125% to 133%");
}

void testQuantizesNoise() {
    // The stored density must not carry the compositor's rounding noise
    // forward, even when this is the first measurement.
    expectResolution(1.0f, 1.250557f, 1.25f, true, "first noisy 125%");
    expectResolution(1.0f, 1.333333f, 1.33f, true, "first 133%");
}

void testClampAndInvalid() {
    expectResolution(1.0f, 0.0f, 1.0f, false, "zero measurement");
    expectResolution(2.0f, -1.0f, 2.0f, false, "negative measurement");
    expectResolution(2.0f, NAN, 2.0f, false, "NaN measurement");
    expectResolution(1.0f, 0.5f, 1.0f, false, "below 1x clamps to current");
    expectResolution(1.0f, 8.0f, 4.0f, true, "above 4x clamps to 4x");
    expectResolution(4.0f, 8.0f, 4.0f, false, "already at 4x");
}

void testToleranceBoundary() {
    expectResolution(1.25f, 1.26f, 1.25f, false, "1% drift");
    expectResolution(1.25f, 1.27f, 1.25f, false, "2% drift");
    expectResolution(1.25f, 1.28f, 1.28f, true, "over tolerance");
}

}  // namespace

int main() {
    testFirstMeasurement();
    testFractionalRoundingIsSteady();
    testRealScaleChanges();
    testQuantizesNoise();
    testClampAndInvalid();
    testToleranceBoundary();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
