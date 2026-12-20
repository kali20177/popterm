// Painter arithmetic: label truncation and menu-row clipping. No SDL, no
// window: these are the pure rules the painters and their layers share.
#include <cstdio>
#include <string>

#include "core/GridGeometry.h"
#include "core/PixelDensity.h"
#include "core/TabBarLayout.h"
#include "core/Types.h"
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

void testLabelFits() {
    const LabelFit fit = fitLabel("abc", 8, 24);
    CHECK(fit.draw);
    CHECK(fit.bytes == 3);
    CHECK(!fit.truncated);

    // Extra room changes nothing: a label that fits is never elided.
    const LabelFit roomy = fitLabel("abc", 8, 1000);
    CHECK(roomy.draw);
    CHECK(roomy.bytes == 3);
    CHECK(!roomy.truncated);
}

void testLabelTruncationBoundary() {
    // 6 cells of 8px in a 3-cell budget: 2 characters plus the ellipsis.
    const LabelFit three = fitLabel("abcdef", 8, 24);
    CHECK(three.draw);
    CHECK(three.bytes == 2);
    CHECK(three.truncated);

    // One pixel less than three cells still fits two cells of text.
    const LabelFit under = fitLabel("abcdef", 8, 23);
    CHECK(under.draw);
    CHECK(under.bytes == 1);
    CHECK(under.truncated);

    // A single-cell budget can only hold the ellipsis.
    const LabelFit one = fitLabel("abcdef", 8, 8);
    CHECK(one.draw);
    CHECK(one.bytes == 0);
    CHECK(one.truncated);

    // The returned prefix always ends on a codepoint boundary.
    const std::string text = "a-very-long-shell-title-that-will-be-elided";
    const LabelFit longFit = fitLabel(text, 8, 80);
    CHECK(longFit.draw);
    CHECK(longFit.truncated);
    CHECK(longFit.bytes > 0 && longFit.bytes < text.size());
    CHECK((static_cast<unsigned char>(text[longFit.bytes]) & 0xC0) != 0x80);
}

void testLabelWideCharacters() {
    // "中文": two 2-cell codepoints, 6 bytes total.
    const std::string cjk = "\xE4\xB8\xAD\xE6\x96\x87";
    CHECK(tabTextWidth(cjk, 8) == 32);

    // Exactly two cells: both characters fit, no ellipsis.
    const LabelFit both = fitLabel(cjk, 8, 32);
    CHECK(both.draw);
    CHECK(both.bytes == 6);
    CHECK(!both.truncated);

    // Three cells: one wide character plus the ellipsis.
    const LabelFit one = fitLabel(cjk, 8, 24);
    CHECK(one.draw);
    CHECK(one.bytes == 3);
    CHECK(one.truncated);

    // Two cells: the ellipsis reserve leaves one cell, which cannot hold a
    // wide character, so only the ellipsis is drawn.
    const LabelFit two = fitLabel(cjk, 8, 16);
    CHECK(two.draw);
    CHECK(two.bytes == 0);
    CHECK(two.truncated);

    // A single cell cannot hold a wide character: only the ellipsis remains.
    const LabelFit narrow = fitLabel(cjk, 8, 8);
    CHECK(narrow.draw);
    CHECK(narrow.bytes == 0);
    CHECK(narrow.truncated);

    // Mixed widths: "a中" is 1 + 2 cells.
    const std::string mixed = "a\xE4\xB8\xAD";
    const LabelFit mixedFit = fitLabel(mixed, 8, 16);
    CHECK(mixedFit.draw);
    CHECK(mixedFit.bytes == 1);
    CHECK(mixedFit.truncated);
}

void testLabelZeroAndNegativeWidth() {
    // No room for even one cell: draw nothing rather than an ellipsis that
    // would spill over the caller's reserved area.
    for (int maxWidth : {0, -1, -100, 7}) {
        const LabelFit fit = fitLabel("abcdef", 8, maxWidth);
        CHECK(!fit.draw);
        CHECK(fit.bytes == 0);
        CHECK(!fit.truncated);
    }

    // Degenerate metrics are rejected, not divided by zero.
    CHECK(!fitLabel("abc", 0, 100).draw);
    CHECK(!fitLabel("abc", -8, 100).draw);

    // Empty text draws nothing even with a huge budget.
    CHECK(!fitLabel("", 8, 1000).draw);
}

void testLabelZeroWidthCodepoints() {
    // A combining mark takes no cells and must stay with its base character
    // when the whole cluster fits.
    const std::string combining = "a\xCC\x81";  // a + U+0301
    const LabelFit fit = fitLabel(combining, 8, 8);
    CHECK(fit.draw);
    CHECK(fit.bytes == combining.size());
    CHECK(!fit.truncated);

    // Control characters take no cells either; the fit walks past them.
    const std::string control = "a\x01" "b";
    const LabelFit ctrl = fitLabel(control, 8, 16);
    CHECK(ctrl.draw);
    CHECK(ctrl.bytes == control.size());
    CHECK(!ctrl.truncated);
}

void testLabelCombiningClusterBoundary() {
    // "e" + U+0301 is one cell: the base takes the column and the mark takes
    // none. Truncation must never leave the mark behind on its own.
    const std::string eAcute = "e\xCC\x81";
    const std::string text = eAcute + "b" + eAcute + "c";

    // Four cells: the whole label fits.
    const LabelFit full = fitLabel(text, 8, 32);
    CHECK(full.draw);
    CHECK(!full.truncated);
    CHECK(full.bytes == text.size());

    // Two cells: one cluster plus the ellipsis, ending after the mark.
    const LabelFit two = fitLabel(text, 8, 16);
    CHECK(two.draw);
    CHECK(two.truncated);
    CHECK(two.bytes == eAcute.size());
    CHECK(text.compare(0, two.bytes, eAcute) == 0);

    // One cell is consumed by the ellipsis, so no cluster is drawn at all.
    const LabelFit one = fitLabel(text, 8, 8);
    CHECK(one.draw);
    CHECK(one.truncated);
    CHECK(one.bytes == 0);

    // A cluster that does not fit the reserved prefix is dropped whole: "a",
    // then the cluster needs the second cell, which the ellipsis took.
    const std::string abCluster = "ab" + eAcute;
    const LabelFit cut = fitLabel(abCluster, 8, 16);
    CHECK(cut.draw);
    CHECK(cut.truncated);
    CHECK(cut.bytes == 1);
    CHECK(abCluster[cut.bytes] == 'b');

    // Wide base + mark: the cluster costs both of its cells and stays whole.
    const std::string wide = "\xE4\xB8\xAD\xCC\x81";  // 中 + U+0301
    const LabelFit wideWhole = fitLabel(wide, 8, 16);
    CHECK(wideWhole.draw);
    CHECK(!wideWhole.truncated);
    CHECK(wideWhole.bytes == wide.size());

    // Four cells of text in a three-cell budget: the wide cluster fits the
    // two-cell prefix after the ellipsis reserve, so it is kept with its mark.
    const std::string wideTail = wide + "xy";
    const LabelFit wideFit = fitLabel(wideTail, 8, 24);
    CHECK(wideFit.draw);
    CHECK(wideFit.truncated);
    CHECK(wideFit.bytes == wide.size());

    // A two-cell budget cannot hold the wide cluster plus the ellipsis.
    const LabelFit wideCut = fitLabel(wide + "x", 8, 16);
    CHECK(wideCut.draw);
    CHECK(wideCut.truncated);
    CHECK(wideCut.bytes == 0);
}

void testGlyphClipBoundary() {
    // Fully right of the edge: origin and texture stay untouched.
    const GlyphClip visible = clipGlyphLeft(20.0f, 8.0f, 12.0f);
    CHECK(visible.draw);
    CHECK(visible.left == 20.0f);
    CHECK(visible.cut == 0.0f);

    // Fully at or left of the edge: nothing is emitted.
    CHECK(!clipGlyphLeft(0.0f, 8.0f, 8.0f).draw);
    CHECK(!clipGlyphLeft(0.0f, 8.0f, 12.0f).draw);

    // Straddling: the visible origin moves to the edge and the hidden width
    // is reported so the caller trims the same fraction from the texture.
    const GlyphClip clipped = clipGlyphLeft(4.0f, 8.0f, 7.5f);
    CHECK(clipped.draw);
    CHECK(clipped.left == 7.5f);
    CHECK(clipped.cut == 3.5f);

    // A zero-width or negative-width glyph never paints.
    CHECK(!clipGlyphLeft(10.0f, 0.0f, 0.0f).draw);
    CHECK(!clipGlyphLeft(10.0f, -1.0f, 0.0f).draw);

    // The default unclipped edge leaves even a negative origin alone.
    const GlyphClip unclipped = clipGlyphLeft(-5.0f, 8.0f, -1.0e9f);
    CHECK(unclipped.draw);
    CHECK(unclipped.left == -5.0f);
    CHECK(unclipped.cut == 0.0f);
}

void testMenuRowsFullPanel() {
    constexpr int itemH = 20;
    // InputRouter sizes the panel as items*itemHeight + 2*padding.
    const int full = itemH * 3 + 2 * kMenuPadding;
    CHECK(visibleMenuRows(full, itemH, kMenuPadding, 3) == 3);
    // Extra height never invents rows.
    CHECK(visibleMenuRows(full + 100, itemH, kMenuPadding, 3) == 3);
    CHECK(visibleMenuRows(full, itemH, kMenuPadding, 2) == 2);
}

void testMenuRowsClampedPanel() {
    constexpr int itemH = 20;
    // Rows end at padding + 3*itemHeight = 64; the panel's bottom padding is
    // not required for the third row to fit.
    CHECK(visibleMenuRows(64, itemH, kMenuPadding, 3) == 3);
    // One pixel less cuts the third row completely.
    CHECK(visibleMenuRows(63, itemH, kMenuPadding, 3) == 2);
    CHECK(visibleMenuRows(44, itemH, kMenuPadding, 3) == 2);
    CHECK(visibleMenuRows(43, itemH, kMenuPadding, 3) == 1);
    CHECK(visibleMenuRows(24, itemH, kMenuPadding, 3) == 1);
    CHECK(visibleMenuRows(23, itemH, kMenuPadding, 3) == 0);
}

void testMenuRowsPaddingBoundary() {
    constexpr int itemH = 20;
    // The top padding alone leaves no room for a row.
    CHECK(visibleMenuRows(kMenuPadding, itemH, kMenuPadding, 3) == 0);
    CHECK(visibleMenuRows(kMenuPadding + itemH, itemH, kMenuPadding, 3) == 1);
    CHECK(visibleMenuRows(kMenuPadding + itemH - 1, itemH, kMenuPadding, 3) ==
          0);
    // Zero padding starts the first row at the panel top.
    CHECK(visibleMenuRows(0, itemH, 0, 3) == 0);
    CHECK(visibleMenuRows(itemH * 3, itemH, 0, 3) == 3);
    CHECK(visibleMenuRows(itemH * 3 - 1, itemH, 0, 3) == 2);
}

void testMenuRowsDegenerate() {
    CHECK(visibleMenuRows(0, 20, kMenuPadding, 3) == 0);
    CHECK(visibleMenuRows(-10, 20, kMenuPadding, 3) == 0);
    CHECK(visibleMenuRows(100, 0, kMenuPadding, 3) == 0);
    CHECK(visibleMenuRows(100, -20, kMenuPadding, 3) == 0);
    CHECK(visibleMenuRows(100, 20, kMenuPadding, 0) == 0);
}

void testMenuRowsNineItems() {
    constexpr int itemH = 20;
    // The context menu has a fixed 9-row list; the full panel fits them all
    // and extra height never invents rows.
    CHECK(kMenuItemCount == 9);
    const int full = itemH * kMenuItemCount + 2 * kMenuPadding;
    CHECK(visibleMenuRows(full, itemH, kMenuPadding, kMenuItemCount) ==
          kMenuItemCount);
    CHECK(visibleMenuRows(full + 100, itemH, kMenuPadding, kMenuItemCount) ==
          kMenuItemCount);
    // One pixel less than the last row's bottom cuts exactly that row.
    CHECK(visibleMenuRows(kMenuPadding + itemH * kMenuItemCount - 1, itemH,
                          kMenuPadding, kMenuItemCount) ==
          kMenuItemCount - 1);
    // The old 3-row panel height clips most of a 9-row menu, which is why the
    // router must size it from kMenuItemCount.
    CHECK(visibleMenuRows(itemH * 3 + 2 * kMenuPadding, itemH, kMenuPadding,
                          kMenuItemCount) == 3);
}

void testMenuStateShape() {
    // The overlay carries one label and one enabled flag per row, and the
    // router's mask uses MenuItem as the bit position. Nine rows need nine
    // bits, so the mask is 16 bits wide.
    MenuOverlay menu;
    CHECK(menu.hovered == -1);
    CHECK(static_cast<int>(menu.labels.size()) == kMenuItemCount);
    CHECK(static_cast<int>(menu.enabled.size()) == kMenuItemCount);
    CHECK(menu.enabled[0]);
    CHECK(menu.enabled[kMenuItemCount - 1]);

    constexpr uint16_t kAllRows =
        static_cast<uint16_t>((1u << kMenuItemCount) - 1u);
    CHECK(menuItemEnabled(kAllRows, 0));
    CHECK(menuItemEnabled(kAllRows, kMenuItemCount - 1));
    CHECK(!menuItemEnabled(0x00, 0));
    CHECK(!menuItemEnabled(kAllRows, -1));
    CHECK(!menuItemEnabled(kAllRows, kMenuItemCount));
    const int paste = static_cast<int>(MenuItem::Paste);
    CHECK(menuItemEnabled(static_cast<uint16_t>(1u << paste), paste));
    CHECK(!menuItemEnabled(static_cast<uint16_t>(1u << paste), paste + 1));

    // The last row (Settings) and the zoom row above it are distinct bits.
    const int zoom = static_cast<int>(MenuItem::TogglePaneZoom);
    CHECK(zoom == kMenuItemCount - 2);
    CHECK(menuItemEnabled(static_cast<uint16_t>(1u << zoom), zoom));
    CHECK(!menuItemEnabled(static_cast<uint16_t>(1u << zoom), zoom + 1));
}

void testSearchBarGeometry() {
    const GridGeometry grid = GridGeometry::compute(900, 600, 8, 16, 8, 30);

    // One cell tall plus 8 px, flush right with one cell of inset, and below
    // the tab strip's grid top.
    const Rect bar = grid.searchBarRect(28);
    CHECK(bar.w == 28 * grid.cellW);
    CHECK(bar.h == grid.cellH + 8);
    CHECK(bar.y == grid.gridTop() + 4);
    CHECK(bar.x >= grid.padding);
    CHECK(bar.x + bar.w == grid.padding + (grid.cols - 1) * grid.cellW);

    // A narrow window clamps the panel to the grid, keeping the right inset.
    const GridGeometry narrow = GridGeometry::compute(160, 120, 8, 16, 8, 30);
    const Rect clamped = narrow.searchBarRect(28);
    CHECK(clamped.w == (narrow.cols - 2) * narrow.cellW);
    CHECK(clamped.x + clamped.w ==
          narrow.padding + (narrow.cols - 1) * narrow.cellW);
    CHECK(clamped.x >= narrow.padding);

    // The 2x2 floor still yields a one-cell panel instead of a negative width.
    const GridGeometry tiny = GridGeometry::compute(1, 1, 8, 16, 8, 30);
    CHECK(tiny.searchBarRect(28).w == tiny.cellW);
    CHECK(tiny.searchBarRect(0).w == tiny.cellW);
}

void testPixelSnapGridLayout() {
    const GridGeometry grid =
        GridGeometry::forPane(3, 1, 7, 13, 12, 5);
    for (const float scale : {1.25f, 1.5f, 2.0f}) {
        const PixelSnap snap{scale, scale};
        float previous = snap.gridX(grid.gridLeft(), grid.cellW, 0);
        for (int col = 0; col < grid.cols; ++col) {
            const float left = snap.gridX(grid.gridLeft(), grid.cellW, col);
            const float right =
                snap.gridX(grid.gridLeft(), grid.cellW, col + 1);
            const float physical = left * scale;
            CHECK(std::fabs(left - previous) < 1e-4f);
            CHECK(right > left);
            if (scale == 2.0f) {
                // Integer scales keep the logical integer boundaries.
                CHECK(std::fabs(left - (grid.gridLeft() + col * grid.cellW)) <
                      1e-4f);
            } else {
                // Fractional scales land the shared boundary on a physical
                // pixel, never between two.
                CHECK(std::fabs(physical - std::round(physical)) < 1e-3f);
            }
            previous = right;
        }
        previous = snap.gridY(grid.gridTop(), grid.cellH, 0);
        for (int row = 0; row < grid.rows; ++row) {
            const float top = snap.gridY(grid.gridTop(), grid.cellH, row);
            const float bottom =
                snap.gridY(grid.gridTop(), grid.cellH, row + 1);
            CHECK(std::fabs(top - previous) < 1e-4f);
            CHECK(bottom > top);
            previous = bottom;
        }
        // A disabled snap is the identity, so 1x/unscaled paths stay exact.
        const PixelSnap off{};
        CHECK(off.gridX(grid.gridLeft(), grid.cellW, 5) ==
              static_cast<float>(grid.gridLeft() + 5 * grid.cellW));
    }
}

void testPixelSnapGlyphSize() {
    const PixelSnap snap{1.25f, 1.25f};
    // 10.1 pt is 12.625 px -> 10.4 pt; the 7.2 pt (9 px) bitmap keeps its
    // width instead of the two corners rounding to 8 or 10 px.
    const float left = snap.x(10.1f);
    const float width = snap.width(7.2f);
    CHECK(std::fabs(left - 10.4f) < 1e-4f);
    CHECK(std::fabs(width - 7.2f) < 1e-4f);
    const float right = left + width;
    CHECK(std::fabs(right * 1.25f - std::round(right * 1.25f)) < 1e-3f);
    // A clipped glyph's visible extent is snapped as its own length.
    CHECK(std::fabs(snap.width(5.7f) - 5.6f) < 1e-4f);
    // Height snapping likewise keeps integer logical sizes at 1x/2x intact.
    const PixelSnap once{1.0f, 1.0f};
    const PixelSnap twice{2.0f, 2.0f};
    CHECK(once.height(17.0f) == 17.0f);
    CHECK(twice.height(17.0f) == 17.0f);
    CHECK(snap.height(13.6f) == 13.6f);
}

void testCornerRadiusClamp() {
    CHECK(effectiveCornerRadius(400, 300, 30) == 30);
    CHECK(effectiveCornerRadius(400, 300, 0) == 0);
    CHECK(effectiveCornerRadius(400, 300, -5) == 0);
    CHECK(effectiveCornerRadius(20, 100, 64) == 10);
    CHECK(effectiveCornerRadius(100, 20, 64) == 10);
    CHECK(effectiveCornerRadius(0, 100, 10) == 0);
    CHECK(effectiveCornerRadius(100, 0, 10) == 0);
}

void testCornerMaskCoverage() {
    constexpr int r = 10;
    // The outer pixel of the tile is empty, while the inner corner pixel is
    // fully inside the rounded shape.
    CHECK(cornerMaskCoverage(0, r, 0, 0) == 0);
    CHECK(cornerMaskCoverage(0, r, r - 1, r - 1) == 255);
    // Top-left coverage is symmetric across the diagonal.
    for (int y = 0; y < r; ++y) {
        for (int x = 0; x < r; ++x) {
            CHECK(cornerMaskCoverage(0, r, x, y) ==
                  cornerMaskCoverage(0, r, y, x));
        }
    }
    // The other corners mirror the top-left tile.
    for (int y = 0; y < r; ++y) {
        for (int x = 0; x < r; ++x) {
            const uint8_t tl = cornerMaskCoverage(0, r, x, y);
            CHECK(cornerMaskCoverage(1, r, r - 1 - x, y) == tl);
            CHECK(cornerMaskCoverage(2, r, x, r - 1 - y) == tl);
            CHECK(cornerMaskCoverage(3, r, r - 1 - x, r - 1 - y) == tl);
        }
    }
    // The straight inner edges are fully covered; only the outer arc fades.
    CHECK(cornerMaskCoverage(0, r, r - 1, 0) == 255);
    CHECK(cornerMaskCoverage(0, r, 0, r - 1) == 255);
    CHECK(cornerMaskCoverage(0, r, 0, 0) == 0);
    // Invalid inputs paint nothing.
    CHECK(cornerMaskCoverage(-1, r, 0, 0) == 0);
    CHECK(cornerMaskCoverage(4, r, 0, 0) == 0);
    CHECK(cornerMaskCoverage(0, 0, 0, 0) == 0);
    CHECK(cornerMaskCoverage(0, r, -1, 0) == 0);
    CHECK(cornerMaskCoverage(0, r, 0, r) == 0);
}

void testClipIntersection() {
    const Rect base{0, 0, 100, 80};
    CHECK(intersectRect(base, Rect{20, 10, 30, 40}) ==
          (Rect{20, 10, 30, 40}));
    CHECK(intersectRect(base, Rect{90, 70, 40, 40}) ==
          (Rect{90, 70, 10, 10}));
    // Disjoint or zero-size inputs collapse to an empty rect; callers pass it
    // to SDL's clip rect where width 0 paints nothing.
    CHECK(intersectRect(base, Rect{120, 0, 20, 20}).w == 0);
    CHECK(intersectRect(base, Rect{0, 120, 20, 20}).h == 0);
    CHECK(intersectRect(Rect{0, 0, 0, 80}, base).w == 0);
    CHECK(intersectRect(base, Rect{-10, -10, 5, 5}).w == 0);
}

void testSlideViewportUsesLogicalCoordinates() {
    // A 960x600 logical scene, regardless of backing scale, slides by half
    // its logical width/height. Passing output pixels (e.g. 1920x1200 at 2x)
    // would double both the offset and viewport; the helper fixes the
    // coordinate space to the logical size the caller passes.
    const Rect shifted = slideViewportRect(-0.5f, -0.25f, 960, 600);
    CHECK(shifted == (Rect{-480, -150, 960, 600}));
    CHECK(slideViewportRect(0.0f, 0.0f, 1200, 750) ==
          (Rect{0, 0, 1200, 750}));
    CHECK(slideViewportRect(1.0f, -1.0f, 960, 600) ==
          (Rect{960, -600, 960, 600}));
    // Fractional logical positions round to whole points rather than
    // truncating toward zero.
    CHECK(slideViewportRect(0.333f, 0.0f, 10, 10).x == 3);
    CHECK(slideViewportRect(-0.5f, 0.0f, 5, 5).x == -3);
    // Degenerate logical sizes never produce negative viewport extents.
    CHECK(slideViewportRect(0.5f, 0.5f, 0, -10) == (Rect{0, 0, 0, 0}));
}

void testCenteredScaleViewportUsesLogicalCoordinates() {
    // At half scale a 960x600 logical scene is centred by moving the SDL
    // viewport origin inward by 25% of the logical size; SDL scales the whole
    // viewport rect by the render scale, so its extent stays logical.
    const Rect half = centeredScaleViewportRect(0.5f, 0.5f, 960, 600);
    CHECK(half == (Rect{480, 300, 960, 600}));
    CHECK(centeredScaleViewportRect(1.0f, 1.0f, 1200, 750) ==
          (Rect{0, 0, 1200, 750}));
    const Rect slight = centeredScaleViewportRect(0.75f, 0.75f, 960, 600);
    CHECK(slight == (Rect{160, 100, 960, 600}));
    CHECK(centeredScaleViewportRect(0.0f, 0.5f, 960, 600) ==
          (Rect{0, 0, 0, 0}));
    CHECK(centeredScaleViewportRect(0.5f, 0.5f, 0, -10) ==
          (Rect{0, 0, 0, 0}));
}

void testWindowOpacityPlan() {
    // Native window alpha owns the configured opacity; the renderer pass must
    // stay neutral so the frame is not multiplied twice.
    const WindowOpacityPlan native = windowOpacityPlan(true, 0.5f);
    CHECK(!native.rendererPass);
    CHECK(native.opacity == 1.0f);

    // Without native alpha the renderer applies the configured opacity once
    // to the completed frame (including during Crt's placeholder dissolve).
    const WindowOpacityPlan fallback = windowOpacityPlan(false, 0.5f);
    CHECK(fallback.rendererPass);
    CHECK(fallback.opacity == 0.5f);
    CHECK(windowOpacityPlan(false, 1.5f).opacity == 1.0f);
    CHECK(windowOpacityPlan(false, -0.2f).opacity == 0.0f);
}

void testSceneContentVisible() {
    // Fully visible resting frame.
    CHECK(sceneContentVisible(1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f));

    // Each animation extreme hides every scene layer: transparent fade frame,
    // zero-width wipe clip, a slide exactly one window away, opaque content
    // cover and opaque CRT placeholder.
    CHECK(!sceneContentVisible(0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f));
    CHECK(!sceneContentVisible(1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f));
    CHECK(!sceneContentVisible(1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f));
    CHECK(!sceneContentVisible(1.0f, 1.0f, -1.0f, 0.0f, 0.0f, 0.0f));
    CHECK(!sceneContentVisible(1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f));
    CHECK(!sceneContentVisible(1.0f, 1.0f, 0.0f, -1.0f, 0.0f, 0.0f));
    CHECK(!sceneContentVisible(1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f));
    CHECK(!sceneContentVisible(1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f));

    // The first reveal frame past any extreme contributes pixels again.
    CHECK(sceneContentVisible(0.01f, 0.01f, 0.99f, -0.99f, 0.99f, 0.99f));
}

}  // namespace

int main() {
    testLabelFits();
    testLabelTruncationBoundary();
    testLabelWideCharacters();
    testLabelZeroAndNegativeWidth();
    testLabelZeroWidthCodepoints();
    testLabelCombiningClusterBoundary();
    testGlyphClipBoundary();
    testMenuRowsFullPanel();
    testMenuRowsClampedPanel();
    testMenuRowsPaddingBoundary();
    testMenuRowsDegenerate();
    testMenuRowsNineItems();
    testMenuStateShape();
    testSearchBarGeometry();
    testPixelSnapGridLayout();
    testPixelSnapGlyphSize();
    testCornerRadiusClamp();
    testCornerMaskCoverage();
    testClipIntersection();
    testSlideViewportUsesLogicalCoordinates();
    testCenteredScaleViewportUsesLogicalCoordinates();
    testWindowOpacityPlan();
    testSceneContentVisible();
    if (gFailures != 0) {
        std::fprintf(stderr, "%d painter check(s) failed\n", gFailures);
        return 1;
    }
    std::printf("painters: all checks passed\n");
    return 0;
}
