// MarkerRailPainter smoke test under SDL's dummy video driver.
//
// Structural only, no pixel assertions (the headless host defines the
// verification boundary, as for the other painters): the rail quads go
// through the real batch and the real frame pipeline, an invisible overlay
// paints nothing, and the draw order around the scrollbar layer is the
// production order. The geometry and colour rules themselves are pinned by
// test_rail.cpp and the pure painter inputs.
#include <SDL3/SDL.h>

#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <vector>

#include "core/GridGeometry.h"
#include "core/Rail.h"
#include "render/MarkerRailPainter.h"
#include "render/MenuPainter.h"
#include "render/Painter.h"
#include "render/Renderer.h"
#include "render/RailTooltipPainter.h"
#include "render/ScrollbarPainter.h"
#include "render/TextPainter.h"
#include "term/ScreenView.h"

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

// Minimal ScreenView: Renderer::draw only reads cols()/rows() and the grid
// painter draws blanks for every cell.
class MockScreen final : public ScreenView {
public:
    int cols() const override { return 40; }
    int rows() const override { return 12; }
    Cell cell(int, int) const override { return Cell{}; }
    CursorState cursor() const override { return CursorState{}; }
    int historyLines() const override { return 200; }
    int scrollOffset() const override { return 0; }
    void scrollUp(int) override {}
    void scrollDown(int) override {}
    void scrollToBottom() override {}
    bool rowWrapped(int) const override { return false; }
    std::string toUtf8(int, int, int, int) const override { return {}; }
    bool rowDirty(int) const override { return false; }
    bool anyDirty() const override { return false; }
    void clearDamage() override {}
    void markAllDirty() override {}
    uint64_t damageGeneration() const override { return 0; }
};

// One finished failure, one finished success and one running command: the
// three dash colourings in a single overlay.
MarkerRailOverlay overlayWithAllStates(const GridGeometry& grid) {
    const std::vector<RailCommand> commands = {{10, 1, true}, {60, 0, true},
                                               {230, 0, false}};
    return layoutMarkerRail(grid.railRect(kRailWidthPx), 230, commands);
}

void testInvisibleOverlayPaintsNothing(SDL_Renderer* renderer) {
    SDL_Texture* atlas = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                           SDL_TEXTUREACCESS_STATIC, 4, 4);
    CHECK(atlas != nullptr);
    if (!atlas) return;

    const Theme theme = makeDefaultTheme();
    MarkerRailPainter painter(theme);
    QuadBatch batch;

    // The default overlay is empty: the painter must bail out before touching
    // the batch, and the flush must stay a clean no-op.
    MarkerRailOverlay hidden;
    batch.begin(renderer, atlas, 4, AtlasRect{0, 0, 4, 4});
    painter.paint(batch, hidden);
    batch.flush();
    CHECK(std::string_view(SDL_GetError()).empty());

    // A track without dashes and dashes without a frame are both "hidden".
    MarkerRailOverlay trackOnly;
    trackOnly.track = Rect{0, 0, kRailWidthPx, 100};
    painter.paint(batch, trackOnly);
    MarkerRailOverlay dashesOnly;
    dashesOnly.dashes.push_back(
        RailDash{Rect{1, 10, kRailWidthPx, kRailPitchPx}, 0, 5, 0, true,
                 false});
    painter.paint(batch, dashesOnly);
    batch.flush();
    CHECK(std::string_view(SDL_GetError()).empty());

    SDL_DestroyTexture(atlas);
}

void testVisibleOverlayFlushesCleanly(SDL_Renderer* renderer) {
    SDL_Texture* atlas = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                           SDL_TEXTUREACCESS_STATIC, 4, 4);
    CHECK(atlas != nullptr);
    if (!atlas) return;

    const GridGeometry grid = GridGeometry::compute(320, 240, 8, 16, 8, 0);
    const MarkerRailOverlay overlay = overlayWithAllStates(grid);
    CHECK(overlay.visible());
    CHECK(overlay.dashes.size() == 3);

    const Theme theme = makeDefaultTheme();
    MarkerRailPainter painter(theme);
    QuadBatch batch;
    batch.begin(renderer, atlas, 4, AtlasRect{0, 0, 4, 4});
    painter.paint(batch, overlay);
    batch.flush();
    CHECK(std::string_view(SDL_GetError()).empty());

    // The rail joins the scrollbar's chrome layer in one batch: scrollbars
    // first, then the rail, then further overlays, all in append order.
    ScrollbarOverlay scrollbar;
    scrollbar.track = grid.scrollbarRect();
    scrollbar.thumb = Rect{scrollbar.track.x, scrollbar.track.y + 4,
                           scrollbar.track.w, 40};
    ScrollbarPainter scrollbarPainter(theme);
    batch.begin(renderer, atlas, 4, AtlasRect{0, 0, 4, 4});
    scrollbarPainter.paint(batch, scrollbar);
    painter.paint(batch, overlay);
    batch.flush();
    CHECK(std::string_view(SDL_GetError()).empty());

    SDL_DestroyTexture(atlas);
}

void testHoveredDashHighlight(SDL_Renderer* renderer) {
    const Theme theme = makeDefaultTheme();
    MarkerRailPainter painter(theme);
    SDL_Texture* atlas = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                           SDL_TEXTUREACCESS_STATIC, 4, 4);
    CHECK(atlas != nullptr);
    if (!atlas) return;

    // Hover raises the alpha of every dash state without touching its hue:
    // the three-state semantics (failure red / done foreground / running
    // faint) survive the highlight.
    for (const RailDash& dash :
         std::vector<RailDash>{
             RailDash{Rect{1, 10, kRailWidthPx, kRailPitchPx}, 0, 5, 1, true,
                      false},
             RailDash{Rect{1, 10, kRailWidthPx, kRailPitchPx}, 1, 5, 0, true,
                      false},
             RailDash{Rect{1, 10, kRailWidthPx, kRailPitchPx}, 2, 5, 0, false,
                      false}}) {
        const SDL_FColor base = railDashColor(theme, dash, 0.0f);
        const SDL_FColor half = railDashColor(theme, dash, 0.5f);
        const SDL_FColor hovered = railDashColor(theme, dash, 1.0f);
        CHECK(base.r == hovered.r);
        CHECK(base.g == hovered.g);
        CHECK(base.b == hovered.b);
        CHECK(half.a > base.a);
        CHECK(hovered.a > half.a);
        CHECK(hovered.a <= 1.0f);
        // Unhovered dashes keep their exact three-state ordering.
        CHECK(base.a > 0.0f && base.a < 1.0f);
    }
    // The strongest base state (a failure) still brightens to full opacity.
    const RailDash failed{Rect{1, 10, kRailWidthPx, kRailPitchPx}, 0, 5, 1,
                          true, false};
    CHECK(railDashColor(theme, failed, 1.0f).a == 1.0f);

    // The overlay renders animated hover progress through the normal paint
    // path: a structural smoke run, no pixel assertions (headless boundary).
    const std::vector<RailCommand> commands = {{0, 1, true}, {50, 0, true}};
    MarkerRailOverlay overlay =
        layoutMarkerRail(Rect{0, 40, kRailWidthPx, 400}, 50, commands);
    overlay.hoveredDash = 1;
    overlay.dashes[1].hoverT = 1.0f;
    CHECK(overlay.visible());

    QuadBatch batch;
    batch.begin(renderer, atlas, 4, AtlasRect{0, 0, 4, 4});
    painter.paint(batch, overlay);
    batch.flush();
    CHECK(std::string_view(SDL_GetError()).empty());

    // Partial hover progress (mid-animation), cleared indices and stale
    // indices all paint cleanly too.
    overlay.hoveredDash = -1;
    overlay.dashes[1].hoverT = 0.35f;
    batch.begin(renderer, atlas, 4, AtlasRect{0, 0, 4, 4});
    painter.paint(batch, overlay);
    overlay.hoveredDash = 99;
    overlay.dashes[1].hoverT = 0.0f;
    painter.paint(batch, overlay);
    batch.flush();
    CHECK(std::string_view(SDL_GetError()).empty());

    SDL_DestroyTexture(atlas);
}

void testRailThroughFramePipeline(SDL_Renderer* renderer) {    // The production entry point: Renderer::draw composes grid -> images ->
    // search -> scrollbar -> marker rail -> tab bar -> menu in one batch.
    const FontSpec font;
    Renderer render;
    const Theme theme = makeDefaultTheme();
    if (auto init = render.init(renderer, font, theme); !init) {
        std::fprintf(stderr, "Renderer::init failed: %s\n",
                     init.error().message.c_str());
        ++gFailures;
        return;
    }
    CHECK(render.cellWidth() > 0);
    CHECK(render.cellHeight() > 0);

    MockScreen screen;
    const GridGeometry grid =
        GridGeometry::compute(320, 240, render.cellWidth(),
                              render.cellHeight(), 8, 0);
    const MarkerRailOverlay overlay = overlayWithAllStates(grid);
    CHECK(overlay.visible());

    SDL_Texture* target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                            SDL_TEXTUREACCESS_TARGET, 320,
                                            240);
    CHECK(target != nullptr);
    if (!target) return;
    CHECK(SDL_SetRenderTarget(renderer, target));
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);

    PaneScene pane;
    pane.screen = &screen;
    pane.rect = Rect{grid.gridLeft(), grid.gridTop(), grid.cols * grid.cellW,
                     grid.rows * grid.cellH};
    pane.cols = grid.cols;
    pane.rows = grid.rows;
    std::vector<PaneScene> panes{pane};

    FrameScene scene;
    scene.windowW = 320;
    scene.windowH = 240;
    scene.panes = std::span<const PaneScene>(panes);
    scene.markerRail = &overlay;
    render.draw(scene);
    CHECK(std::string_view(SDL_GetError()).empty());

    // An invisible rail (nullptr, the App's hidden path) draws the same frame
    // without touching the rail painter.
    scene.markerRail = nullptr;
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    render.draw(scene);
    CHECK(std::string_view(SDL_GetError()).empty());

    CHECK(SDL_SetRenderTarget(renderer, nullptr));
    SDL_DestroyTexture(target);
}

// Two panes, a divider and the focused pane's border go through the real
// frame pipeline. Structural only: the clip rects and draw order must not
// raise SDL errors; the geometry itself is pinned by test_panes.
void testMultiPaneFrame(SDL_Renderer* renderer) {
    const FontSpec font;
    Renderer render;
    const Theme theme = makeDefaultTheme();
    if (auto init = render.init(renderer, font, theme); !init) {
        std::fprintf(stderr, "Renderer::init failed: %s\n",
                     init.error().message.c_str());
        ++gFailures;
        return;
    }
    const int cw = render.cellWidth();
    const int ch = render.cellHeight();
    MockScreen left;
    MockScreen right;
    const int cols = left.cols();
    const int rows = left.rows();
    const Rect leftRect{8, 0, cols * cw, rows * ch};
    const Rect rightRect{8 + cols * cw, 0, cols * cw, rows * ch};
    const int windowW = 16 + 2 * cols * cw;
    const int windowH = rows * ch + 16;

    PaneScene a;
    a.screen = &left;
    a.rect = leftRect;
    a.cols = cols;
    a.rows = rows;
    PaneScene b;
    b.screen = &right;
    b.rect = rightRect;
    b.cols = cols;
    b.rows = rows;
    b.focused = true;
    std::vector<PaneScene> panes{a, b};

    PaneDivider divider;
    divider.splitId = 1;
    divider.axis = SplitAxis::Columns;
    divider.rect = Rect{rightRect.x, 0, 1, rows * ch};
    divider.hit = Rect{rightRect.x - 3, 0, 6, rows * ch};
    divider.area = Rect{8, 0, 2 * cols * cw, rows * ch};
    divider.firstCells = cols;
    divider.secondCells = cols;
    divider.totalCells = 2 * cols;
    const PaneDivider dividers[] = {divider};
    const PaneBorderRects border = paneBorderRects(rightRect);

    SearchOverlay search;
    search.rect = Rect{rightRect.x + 8, 4, 120, ch + 8};
    search.query = "x";
    search.current = 0;
    search.total = 1;
    ScrollbarOverlay scrollbar;
    scrollbar.track = Rect{rightRect.x + cols * cw - 8, 0, 8, rows * ch};
    scrollbar.thumb = Rect{scrollbar.track.x, 0, 8, rows * ch / 2};

    FrameScene scene;
    scene.windowW = windowW;
    scene.windowH = windowH;
    scene.focused = true;
    scene.panes = std::span<const PaneScene>(panes);
    scene.dividers = std::span<const PaneDivider>(dividers);
    scene.hoveredDivider = 1;
    scene.focusBorder = &border;
    scene.search = &search;
    scene.scrollbar = &scrollbar;

    SDL_Texture* target =
        SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                          SDL_TEXTUREACCESS_TARGET, windowW, windowH);
    CHECK(target != nullptr);
    if (!target) return;
    CHECK(SDL_SetRenderTarget(renderer, target));
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    render.draw(scene);
    CHECK(std::string_view(SDL_GetError()).empty());

    // A single pane has no divider or border; the same pipeline still draws.
    std::vector<PaneScene> single{b};
    scene.panes = std::span<const PaneScene>(single);
    scene.dividers = {};
    scene.focusBorder = nullptr;
    scene.search = nullptr;
    scene.scrollbar = nullptr;
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    render.draw(scene);
    CHECK(std::string_view(SDL_GetError()).empty());

    CHECK(SDL_SetRenderTarget(renderer, nullptr));
    SDL_DestroyTexture(target);
}

// ---------------------------------------------------------------------------
// Hover tooltip: panel chrome and paint order.
// ---------------------------------------------------------------------------

// A tooltip with a prefixed command line, two output lines and the status
// line, matching what App assembles for a finished failed command.
RailTooltip tooltipWithContent() {
    RailTooltip tooltip;
    tooltip.lines = {"~ cargo test --all", "running 3 tests", "test failed"};
    tooltip.outputBegin = 1;
    tooltip.outputEnd = 3;
    tooltip.statusIndex = 3;
    tooltip.lines.push_back(railStatusText(101, UiLanguage::English));
    tooltip.statusDone = true;
    tooltip.statusExit = 101;
    tooltip.rect = Rect{20, 30, 160, 4 * 18 + 2 * kRailTooltipPaddingPx};
    return tooltip;
}

void testTooltipHiddenWithoutHover(SDL_Renderer* renderer) {
    SDL_Texture* atlas = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                           SDL_TEXTUREACCESS_STATIC, 4, 4);
    CHECK(atlas != nullptr);
    if (!atlas) return;

    const Theme theme = makeDefaultTheme();
    TextPainter text;
    CHECK(text.init(atlas, 4, FontSpec{}));
    RailTooltipPainter painter{text, theme};
    QuadBatch batch;

    // The default tooltip (no lines) paints nothing, exactly like a hidden
    // rail overlay: the painter bails out before touching the batch.
    RailTooltip hidden;
    batch.begin(renderer, atlas, 4, AtlasRect{0, 0, 4, 4});
    painter.paint(batch, hidden);
    batch.flush();
    CHECK(std::string_view(SDL_GetError()).empty());

    // A rect without lines and lines without a rect are both hidden.
    hidden.rect = Rect{10, 10, 80, 40};
    painter.paint(batch, hidden);
    hidden.rect = Rect{};
    hidden.lines.push_back("x");
    painter.paint(batch, hidden);
    batch.flush();
    CHECK(std::string_view(SDL_GetError()).empty());

    SDL_DestroyTexture(atlas);
}

void testTooltipPaintsTopmost(SDL_Renderer* renderer) {
    SDL_Texture* atlas = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                           SDL_TEXTUREACCESS_STATIC, 128,
                                           128);
    CHECK(atlas != nullptr);
    if (!atlas) return;

    const Theme theme = makeDefaultTheme();
    TextPainter text;
    CHECK(text.init(atlas, 128, FontSpec{}));

    // The context menu is the topmost panel today; the tooltip paints after
    // it in the same batch, so this append order is the production order and
    // the flush must stay clean end to end.
    MenuOverlay menu;
    menu.x = 40;
    menu.y = 60;
    menu.w = 100;
    menu.h = 80;
    menu.itemHeight = 20;
    menu.labels[0] = "Copy";
    menu.labels[1] = "Paste";
    menu.labels[2] = "New Tab";
    MenuPainter menuPainter{text, theme};
    RailTooltipPainter tooltipPainter{text, theme};

    const RailTooltip tooltip = tooltipWithContent();
    CHECK(tooltip.visible());
    QuadBatch batch;
    batch.begin(renderer, atlas, 128, text.white());
    menuPainter.paint(batch, menu);
    tooltipPainter.paint(batch, tooltip);
    batch.flush();
    CHECK(std::string_view(SDL_GetError()).empty());
    // Painting the output snippet opened the derived small variant, whose
    // metrics are strictly shorter than the normal command line's.
    CHECK(text.cellHeight(TextSize::Small) > 0);
    CHECK(text.cellHeight(TextSize::Small) < text.cellHeight());

    // A status-only tooltip (an empty input) for both finished states, and a
    // no-status tooltip (a still-running command: command text only, no
    // divider or status colour) all build and paint through the same path.
    for (const int exit : {0, 3}) {
        RailTooltip statusOnly;
        statusOnly.lines.push_back(railStatusText(exit, UiLanguage::English));
        statusOnly.statusIndex = 0;
        statusOnly.statusDone = true;
        statusOnly.statusExit = exit;
        statusOnly.rect = Rect{10, 10, 60, 24};
        CHECK(statusOnly.visible());
        batch.begin(renderer, atlas, 128, text.white());
        tooltipPainter.paint(batch, statusOnly);
        batch.flush();
        CHECK(std::string_view(SDL_GetError()).empty());
    }
    RailTooltip running;
    running.lines.push_back("cargo test");  // no status line until its D
    running.statusIndex = -1;
    running.statusDone = false;
    running.rect = Rect{10, 10, 90, 24};
    CHECK(running.visible());
    batch.begin(renderer, atlas, 128, text.white());
    tooltipPainter.paint(batch, running);
    batch.flush();
    CHECK(std::string_view(SDL_GetError()).empty());

    // A running command with output mixes the two sizes without a status row.
    RailTooltip runningOutput;
    runningOutput.lines = {"~ cargo test", "running 3 tests"};
    runningOutput.outputBegin = 1;
    runningOutput.outputEnd = 2;
    runningOutput.statusIndex = -1;
    runningOutput.statusDone = false;
    runningOutput.rect = Rect{10, 10, 140, 60};
    CHECK(runningOutput.visible());
    batch.begin(renderer, atlas, 128, text.white());
    tooltipPainter.paint(batch, runningOutput);
    batch.flush();
    CHECK(std::string_view(SDL_GetError()).empty());

    SDL_DestroyTexture(atlas);
}

void testTooltipThroughFramePipeline(SDL_Renderer* renderer) {
    // The production entry point: the tooltip rides FrameScene after the
    // context menu, topmost of the whole frame.
    const FontSpec font;
    Renderer render;
    const Theme theme = makeDefaultTheme();
    if (auto init = render.init(renderer, font, theme); !init) {
        std::fprintf(stderr, "Renderer::init failed: %s\n",
                     init.error().message.c_str());
        ++gFailures;
        return;
    }

    RailTooltip tooltip = tooltipWithContent();
    MenuOverlay menu;
    menu.x = 40;
    menu.y = 60;
    menu.w = 100;
    menu.h = 80;
    menu.itemHeight = 20;
    menu.labels[0] = "Copy";
    menu.labels[1] = "Paste";
    menu.labels[2] = "New Tab";

    SDL_Texture* target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                            SDL_TEXTUREACCESS_TARGET, 320,
                                            240);
    CHECK(target != nullptr);
    if (!target) return;
    CHECK(SDL_SetRenderTarget(renderer, target));

    FrameScene scene;
    scene.windowW = 320;
    scene.windowH = 240;
    scene.menu = &menu;
    scene.railTooltip = &tooltip;
    render.draw(scene);
    CHECK(std::string_view(SDL_GetError()).empty());

    // A hidden tooltip (nullptr, the App's no-hover path) draws the same
    // frame cleanly.
    scene.railTooltip = nullptr;
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    render.draw(scene);
    CHECK(std::string_view(SDL_GetError()).empty());

    CHECK(SDL_SetRenderTarget(renderer, nullptr));
    SDL_DestroyTexture(target);
}

}  // namespace

int main() {
    // 77 is CTest's SKIP_RETURN_CODE for this test (tests/CMakeLists.txt).
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::printf("skipped: SDL dummy video driver unavailable: %s\n",
                    SDL_GetError());
        return 77;
    }
    const char* driver = SDL_GetCurrentVideoDriver();
    if (!driver || std::string_view(driver) != "dummy") {
        std::printf("skipped: SDL dummy video driver not selected (got %s)\n",
                    driver ? driver : "none");
        SDL_Quit();
        return 77;
    }

    SDL_Window* window =
        SDL_CreateWindow("popterm-rail-tests", 320, 240, SDL_WINDOW_HIDDEN);
    if (!window) {
        std::printf("skipped: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 77;
    }
    SDL_Renderer* renderer = SDL_CreateRenderer(window, nullptr);
    if (!renderer) {
        std::printf("skipped: SDL_CreateRenderer failed: %s\n",
                    SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 77;
    }
    std::printf("renderer: %s\n", SDL_GetRendererName(renderer));

    testInvisibleOverlayPaintsNothing(renderer);
    testVisibleOverlayFlushesCleanly(renderer);
    testHoveredDashHighlight(renderer);
    testRailThroughFramePipeline(renderer);
    testMultiPaneFrame(renderer);
    testTooltipHiddenWithoutHover(renderer);
    testTooltipPaintsTopmost(renderer);
    testTooltipThroughFramePipeline(renderer);

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all marker rail painter tests passed\n");
    return EXIT_SUCCESS;
}
