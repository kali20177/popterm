// Renderer animation-path checks under SDL's dummy video driver.
//
// The pure rectangle/opacity rules are covered by test_painters.cpp. This
// test covers the part that needs a real SDL_Renderer: Renderer::draw keeps a
// caller-set outer clip (wipe reveal / crt tube band) across per-pane clips,
// so overlays and the placeholder after the scene stay inside the reveal.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

#include "core/Types.h"
#include "render/Painter.h"
#include "render/Renderer.h"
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

// Every cell carries a solid red background so the pane grid paints
// everywhere if its clip ignores the caller's outer clip.
class RedScreen final : public ScreenView {
public:
    int cols() const override { return 40; }
    int rows() const override { return 10; }
    Cell cell(int, int) const override {
        Cell c;
        c.bg = Color::rgb(255, 0, 0);
        return c;
    }
    CursorState cursor() const override { return CursorState{}; }
    int historyLines() const override { return 0; }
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

std::vector<uint8_t> readTarget(SDL_Renderer* renderer, int width, int height) {
    std::vector<uint8_t> pixels;
    SDL_FlushRenderer(renderer);
    SDL_Surface* raw = SDL_RenderReadPixels(renderer, nullptr);
    if (!raw) {
        std::fprintf(stderr, "SDL_RenderReadPixels failed: %s\n",
                     SDL_GetError());
        ++gFailures;
        return pixels;
    }
    SDL_Surface* converted = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(raw);
    if (!converted) {
        std::fprintf(stderr, "SDL_ConvertSurface failed: %s\n",
                     SDL_GetError());
        ++gFailures;
        return pixels;
    }
    pixels.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
    if (!SDL_LockSurface(converted)) {
        ++gFailures;
        SDL_DestroySurface(converted);
        return pixels;
    }
    const auto* source = static_cast<const uint8_t*>(converted->pixels);
    for (int y = 0; y < height; ++y) {
        std::memcpy(&pixels[static_cast<size_t>(y) * static_cast<size_t>(width) *
                            4u],
                    source + static_cast<size_t>(y) *
                                 static_cast<size_t>(converted->pitch),
                    static_cast<size_t>(width) * 4u);
    }
    SDL_UnlockSurface(converted);
    SDL_DestroySurface(converted);
    return pixels;
}

void checkPixel(const std::vector<uint8_t>& pixels, int width, int x, int y,
                uint8_t r, uint8_t g, uint8_t b) {
    const size_t offset =
        (static_cast<size_t>(y) * static_cast<size_t>(width) +
         static_cast<size_t>(x)) *
        4u;
    if (offset + 4u > pixels.size()) {
        std::fprintf(stderr, "pixel(%d,%d): readback is empty\n", x, y);
        ++gFailures;
        return;
    }
    const uint8_t* p = &pixels[offset];
    if (p[0] != r || p[1] != g || p[2] != b) {
        std::fprintf(stderr,
                     "pixel(%d,%d): expected %u,%u,%u got %u,%u,%u\n", x, y,
                     r, g, b, p[0], p[1], p[2]);
        ++gFailures;
    }
}

void testOuterClipSurvivesPanes(SDL_Renderer* renderer) {
    constexpr int kWidth = 200;
    constexpr int kHeight = 100;
    SDL_Texture* target =
        SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                          SDL_TEXTUREACCESS_TARGET, kWidth, kHeight);
    CHECK(target != nullptr);
    if (!target) return;

    Renderer render;
    const Theme theme = makeDefaultTheme();
    if (auto init = render.init(renderer, FontSpec{}, theme); !init) {
        std::fprintf(stderr, "Renderer::init failed: %s\n",
                     init.error().message.c_str());
        ++gFailures;
        SDL_DestroyTexture(target);
        return;
    }

    RedScreen screen;
    PaneScene pane;
    pane.screen = &screen;
    pane.rect = Rect{0, 0, kWidth, kHeight};
    pane.cols = 40;
    pane.rows = 10;
    std::vector<PaneScene> panes{pane};

    MenuOverlay menu;
    menu.x = 120;
    menu.y = 10;
    menu.w = 70;
    menu.h = 80;
    menu.itemHeight = 16;

    FrameScene scene;
    scene.windowW = kWidth;
    scene.windowH = kHeight;
    scene.panes = std::span<const PaneScene>(panes);
    scene.menu = &menu;

    CHECK(SDL_SetRenderTarget(renderer, target));
    SDL_SetRenderDrawColor(renderer, 0, 0, 255, 255);
    SDL_RenderClear(renderer);
    const SDL_Rect reveal{0, 0, kWidth / 2, kHeight};
    CHECK(SDL_SetRenderClipRect(renderer, &reveal));

    render.draw(scene);
    CHECK(SDL_RenderClipEnabled(renderer));
    SDL_Rect remaining{};
    CHECK(SDL_GetRenderClipRect(renderer, &remaining));
    CHECK(remaining.x == reveal.x && remaining.y == reveal.y &&
          remaining.w == reveal.w && remaining.h == reveal.h);

    // The pane's red background and the right-side menu must not leak into
    // the clipped-out half; the left half carries the pane's red.
    std::vector<uint8_t> pixels = readTarget(renderer, kWidth, kHeight);
    checkPixel(pixels, kWidth, 20, 20, 255, 0, 0);
    checkPixel(pixels, kWidth, 140, 40, 0, 0, 255);

    // The outer clip is still active for the crt placeholder painted after
    // the scene; a full-window fill may only touch the revealed half.
    SDL_SetRenderDrawColor(renderer, 0, 255, 0, 255);
    const SDL_FRect full{0.0f, 0.0f, static_cast<float>(kWidth),
                         static_cast<float>(kHeight)};
    SDL_RenderFillRect(renderer, &full);
    pixels = readTarget(renderer, kWidth, kHeight);
    checkPixel(pixels, kWidth, 20, 20, 0, 255, 0);
    checkPixel(pixels, kWidth, 140, 40, 0, 0, 255);

    // Revealing the full clip on a later frame replays the cached pane
    // geometry under the new clip, so the previously clipped half appears.
    const SDL_Rect fullClip{0, 0, kWidth, kHeight};
    CHECK(SDL_SetRenderClipRect(renderer, &fullClip));
    render.draw(scene);
    pixels = readTarget(renderer, kWidth, kHeight);
    checkPixel(pixels, kWidth, 20, 20, 255, 0, 0);
    checkPixel(pixels, kWidth, 140, 95, 255, 0, 0);

    SDL_SetRenderClipRect(renderer, nullptr);
    CHECK(SDL_SetRenderTarget(renderer, nullptr));
    SDL_DestroyTexture(target);
}

// The in-app attention reminder is painted around the whole window in the
// theme cursor colour, even with no visible panes, so a visual bell or a
// notification fallback does not depend on the taskbar noticing a flash.
void testAttentionBorderPaints(SDL_Renderer* renderer) {
    constexpr int kWidth = 120;
    constexpr int kHeight = 80;
    SDL_Texture* target =
        SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                          SDL_TEXTUREACCESS_TARGET, kWidth, kHeight);
    CHECK(target != nullptr);
    if (!target) return;

    Renderer render;
    const Theme theme = makeDefaultTheme();
    if (auto init = render.init(renderer, FontSpec{}, theme); !init) {
        std::fprintf(stderr, "Renderer::init failed: %s\n",
                     init.error().message.c_str());
        ++gFailures;
        SDL_DestroyTexture(target);
        return;
    }

    FrameScene scene;
    scene.windowW = kWidth;
    scene.windowH = kHeight;
    scene.attention = 1.0f;

    CHECK(SDL_SetRenderTarget(renderer, target));
    SDL_SetRenderDrawColor(renderer, 0, 0, 255, 255);
    SDL_RenderClear(renderer);
    render.draw(scene);

    const uint32_t cursor = theme.resolve(theme.cursor);
    const uint8_t cr = static_cast<uint8_t>((cursor >> 16) & 0xFFu);
    const uint8_t cg = static_cast<uint8_t>((cursor >> 8) & 0xFFu);
    const uint8_t cb = static_cast<uint8_t>(cursor & 0xFFu);
    std::vector<uint8_t> pixels = readTarget(renderer, kWidth, kHeight);
    checkPixel(pixels, kWidth, 0, 0, cr, cg, cb);
    checkPixel(pixels, kWidth, kWidth - 1, 0, cr, cg, cb);
    checkPixel(pixels, kWidth, 0, kHeight - 1, cr, cg, cb);
    checkPixel(pixels, kWidth, kWidth - 1, kHeight - 1, cr, cg, cb);

    // With no attention the border disappears and the base theme fill shows.
    // The idle reclaim drops the frame batch storage between frames; the next
    // draw must rebuild it and paint identically.
    render.releaseIdleMemory();
    scene.attention = 0.0f;
    render.draw(scene);
    const uint32_t background = theme.resolve(theme.defaultBg);
    pixels = readTarget(renderer, kWidth, kHeight);
    checkPixel(pixels, kWidth, 0, 0,
               static_cast<uint8_t>((background >> 16) & 0xFFu),
               static_cast<uint8_t>((background >> 8) & 0xFFu),
               static_cast<uint8_t>(background & 0xFFu));

    CHECK(SDL_SetRenderTarget(renderer, nullptr));
    SDL_DestroyTexture(target);
}

// The renderer exposes the same capability that decides whether the in-app
// opacity/corner pass can run, so the settings panel can gate those rows
// without guessing from a renderer name.
void testWindowEffectsCapability(SDL_Renderer* renderer) {
    Renderer uninitialized;
    CHECK(!uninitialized.windowEffectsSupported());

    Renderer render;
    if (auto init = render.init(renderer, FontSpec{}, makeDefaultTheme());
        !init) {
        std::fprintf(stderr, "Renderer::init failed: %s\n",
                     init.error().message.c_str());
        ++gFailures;
        return;
    }
    const bool supported = render.windowEffectsSupported();
    CHECK(render.windowEffectsSupported() == supported);
    // Asking for an effect must agree with the advertised capability.
    const bool effect = render.applyWindowEffects(64, 32, 0.5f, 8);
    CHECK(effect == supported);
    const bool corners = render.applyWindowCorners(64, 32, 8);
    CHECK(corners == supported);
    const bool opacity = render.applyWindowOpacity(64, 32, 0.5f);
    CHECK(opacity == supported);
    // No-op requests succeed even without custom blend support.
    CHECK(render.applyWindowEffects(64, 32, 1.0f, 0));
    CHECK(render.applyWindowCorners(64, 32, 0));
    CHECK(render.applyWindowOpacity(64, 32, 1.0f));
    render.shutdown();
    CHECK(!render.windowEffectsSupported());
}

// Solid cell backgrounds selected by a checkerboard so every neighbouring
// cell has a distinct colour; this is the simplest way to see one-pixel gaps
// or overlaps between snapped cell boundaries in readback.
class CheckerScreen final : public ScreenView {
public:
    CheckerScreen(int cols, int rows) : cols_(cols), rows_(rows) {}
    int cols() const override { return cols_; }
    int rows() const override { return rows_; }
    Cell cell(int x, int y) const override {
        static constexpr uint32_t kColors[4] = {0xFF0000u, 0x00FF00u,
                                                0x0000FFu, 0xFFFF00u};
        const uint32_t rgb = kColors[(x + y * 2) & 3];
        Cell c;
        c.bg = Color::rgb(static_cast<uint8_t>((rgb >> 16) & 0xFFu),
                          static_cast<uint8_t>((rgb >> 8) & 0xFFu),
                          static_cast<uint8_t>(rgb & 0xFFu));
        return c;
    }
    CursorState cursor() const override {
        CursorState c;
        c.visible = false;
        return c;
    }
    int historyLines() const override { return 0; }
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

private:
    int cols_;
    int rows_;
};

// Records cell reads so a test can tell a geometry rebuild from a cached
// replay, and lets the test change content + damage generation between frames.
class CountingScreen final : public ScreenView {
public:
    CountingScreen(int cols, int rows) : cols_(cols), rows_(rows) {}
    int cols() const override { return cols_; }
    int rows() const override { return rows_; }
    Cell cell(int, int) const override {
        ++cellReads;
        Cell c;
        c.bg = background;
        return c;
    }
    CursorState cursor() const override {
        CursorState c;
        c.visible = cursorVisible;
        c.shape = 1;
        return c;
    }
    int historyLines() const override { return 0; }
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
    uint64_t damageGeneration() const override { return generation; }
    uint64_t graphicsEpoch() const override { return epoch; }

    Color background = Color::rgb(255, 0, 0);
    bool cursorVisible = false;
    mutable int cellReads = 0;
    mutable uint64_t generation = 1;
    uint64_t epoch = 0;

private:
    int cols_;
    int rows_;
};

void testContentHiddenAndLayerReuse(SDL_Renderer* renderer) {
    constexpr int kWidth = 200;
    constexpr int kHeight = 100;
    SDL_Texture* target =
        SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                          SDL_TEXTUREACCESS_TARGET, kWidth, kHeight);
    CHECK(target != nullptr);
    if (!target) return;

    Renderer render;
    Theme theme = makeDefaultTheme();
    if (auto init = render.init(renderer, FontSpec{}, theme); !init) {
        std::fprintf(stderr, "Renderer::init failed: %s\n",
                     init.error().message.c_str());
        ++gFailures;
        SDL_DestroyTexture(target);
        return;
    }
    const int cw = render.cellWidth();
    const int ch = render.cellHeight();
    CHECK(cw > 0 && ch > 0);
    if (cw <= 0 || ch <= 0) {
        render.shutdown();
        SDL_DestroyTexture(target);
        return;
    }
    const int cols = std::max(1, std::min(4, kWidth / cw));
    const int rows = std::max(1, std::min(3, kHeight / ch));
    CountingScreen screen(cols, rows);
    PaneScene pane;
    pane.screen = &screen;
    pane.rect = Rect{0, 0, cols * cw, rows * ch};
    pane.cols = cols;
    pane.rows = rows;
    pane.focused = true;
    pane.cursorVisible = true;
    std::vector<PaneScene> panes{pane};

    FrameScene scene;
    scene.windowW = kWidth;
    scene.windowH = kHeight;
    scene.focused = true;
    scene.panes = std::span<const PaneScene>(panes);

    const uint32_t bgRgb = theme.resolve(theme.defaultBg);
    const auto bgRed = static_cast<uint8_t>((bgRgb >> 16) & 0xFFu);
    const auto bgGreen = static_cast<uint8_t>((bgRgb >> 8) & 0xFFu);
    const auto bgBlue = static_cast<uint8_t>(bgRgb & 0xFFu);

    CHECK(SDL_SetRenderTarget(renderer, target));
    // A covered first frame paints the base background and performs no cell
    // reads or glyph lookups at all.
    SDL_SetRenderDrawColor(renderer, 0, 0, 255, 255);
    SDL_RenderClear(renderer);
    scene.contentHidden = true;
    screen.cellReads = 0;
    render.draw(scene);
    CHECK(screen.cellReads == 0);
    std::vector<uint8_t> pixels = readTarget(renderer, kWidth, kHeight);
    checkPixel(pixels, kWidth, kWidth / 2, kHeight / 2, bgRed, bgGreen,
               bgBlue);

    // The reveal frame draws the whole grid, then the following identical
    // frame replays cached geometry with no cell reads and identical pixels.
    scene.contentHidden = false;
    screen.cellReads = 0;
    render.draw(scene);
    CHECK(screen.cellReads > 0);
    const int firstReads = screen.cellReads;
    pixels = readTarget(renderer, kWidth, kHeight);
    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < cols; ++col) {
            checkPixel(pixels, kWidth, col * cw + cw / 2,
                       row * ch + ch / 2, 255, 0, 0);
        }
    }

    screen.cellReads = 0;
    render.draw(scene);
    CHECK(screen.cellReads == 0);
    pixels = readTarget(renderer, kWidth, kHeight);
    checkPixel(pixels, kWidth, (cols - 1) * cw + cw / 2,
               (rows - 1) * ch + ch / 2, 255, 0, 0);

    // Changing only the backing scale (window-size animation) keeps the
    // scale-independent plan: no cell scan, geometry re-snapped and cached.
    scene.pixelScaleX = 1.25f;
    scene.pixelScaleY = 1.25f;
    screen.cellReads = 0;
    render.draw(scene);
    CHECK(screen.cellReads == 0);
    pixels = readTarget(renderer, kWidth, kHeight);
    checkPixel(pixels, kWidth,
               static_cast<int>(std::lround(cw * 1.25f)) + cw / 2,
               static_cast<int>(std::lround(ch * 1.25f)) + ch / 2, 255, 0, 0);
    render.draw(scene);
    CHECK(screen.cellReads == 0);
    scene.pixelScaleX = 0.0f;
    scene.pixelScaleY = 0.0f;
    render.draw(scene);
    CHECK(screen.cellReads == 0);

    // A covered animation frame between two visible ones leaves the cached
    // terminal geometry valid: reveal after first frame costs no rebuild.
    scene.contentHidden = true;
    screen.cellReads = 0;
    render.draw(scene);
    CHECK(screen.cellReads == 0);
    scene.contentHidden = false;
    render.draw(scene);
    CHECK(screen.cellReads == 0);

    // A screen mutation advances the damage generation and rebuilds once; the
    // next identical frame is a cache hit again.
    screen.background = Color::rgb(0, 255, 0);
    ++screen.generation;
    screen.cellReads = 0;
    render.draw(scene);
    CHECK(screen.cellReads > 0);
    CHECK(screen.cellReads == firstReads);
    pixels = readTarget(renderer, kWidth, kHeight);
    checkPixel(pixels, kWidth, cw / 2, ch / 2, 0, 255, 0);
    screen.cellReads = 0;
    render.draw(scene);
    CHECK(screen.cellReads == 0);

    // Cursor visibility and theme changes invalidate the cached geometry too.
    const uint32_t cursorRgb = theme.resolve(theme.cursor);
    screen.cursorVisible = true;
    ++screen.generation;
    screen.cellReads = 0;
    render.draw(scene);
    CHECK(screen.cellReads > 0);
    pixels = readTarget(renderer, kWidth, kHeight);
    checkPixel(pixels, kWidth, cw / 2, ch / 2,
               static_cast<uint8_t>((cursorRgb >> 16) & 0xFFu),
               static_cast<uint8_t>((cursorRgb >> 8) & 0xFFu),
               static_cast<uint8_t>(cursorRgb & 0xFFu));
    pane.cursorVisible = false;
    panes[0] = pane;
    screen.cellReads = 0;
    render.draw(scene);
    CHECK(screen.cellReads > 0);
    pixels = readTarget(renderer, kWidth, kHeight);
    checkPixel(pixels, kWidth, cw / 2, ch / 2, 0, 255, 0);

    Theme changed = theme;
    changed.defaultBg = Color::rgb(10, 20, 30);
    render.setTheme(changed);
    screen.cellReads = 0;
    render.draw(scene);
    CHECK(screen.cellReads > 0);
    pixels = readTarget(renderer, kWidth, kHeight);
    checkPixel(pixels, kWidth, kWidth - 1, kHeight - 1, 10, 20, 30);

    // A new screen identity at the same address (different graphics epoch)
    // must invalidate the cached geometry even if the generation matches.
    screen.background = Color::rgb(255, 0, 0);
    screen.epoch = 1;
    screen.cellReads = 0;
    render.draw(scene);
    CHECK(screen.cellReads > 0);
    pixels = readTarget(renderer, kWidth, kHeight);
    checkPixel(pixels, kWidth, cw / 2, ch / 2, 255, 0, 0);
    screen.cellReads = 0;
    render.draw(scene);
    CHECK(screen.cellReads == 0);

    SDL_SetRenderClipRect(renderer, nullptr);
    CHECK(SDL_SetRenderTarget(renderer, nullptr));
    render.shutdown();
    SDL_DestroyTexture(target);
}

void checkCellColor(const std::vector<uint8_t>& pixels, int width, int x,
                    int y, int cell, int row, const char* what) {
    static constexpr uint8_t kColors[4][3] = {
        {255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0}};
    const int idx = (cell + row * 2) & 3;
    const size_t offset =
        (static_cast<size_t>(y) * static_cast<size_t>(width) +
         static_cast<size_t>(x)) * 4u;
    if (offset + 4u > pixels.size()) {
        std::fprintf(stderr, "%s: pixel(%d,%d) outside readback\n", what, x,
                     y);
        ++gFailures;
        return;
    }
    const uint8_t* p = &pixels[offset];
    if (p[0] != kColors[idx][0] || p[1] != kColors[idx][1] ||
        p[2] != kColors[idx][2]) {
        std::fprintf(stderr,
                     "%s: pixel(%d,%d) cell %d row %d expected %u,%u,%u got "
                     "%u,%u,%u\n",
                     what, x, y, cell, row, kColors[idx][0], kColors[idx][1],
                     kColors[idx][2], p[0], p[1], p[2]);
        ++gFailures;
    }
}

void testFractionalScaleGridAlignment(SDL_Renderer* renderer) {
    constexpr int kLogicalW = 160;
    constexpr int kLogicalH = 80;
    constexpr int kTargetW = 200;
    constexpr int kTargetH = 100;
    constexpr float kScale = 1.25f;

    SDL_Texture* target =
        SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                          SDL_TEXTUREACCESS_TARGET, kTargetW, kTargetH);
    CHECK(target != nullptr);
    if (!target) return;

    Renderer render;
    const Theme theme = makeDefaultTheme();
    if (auto init = render.init(renderer, FontSpec{}, theme); !init) {
        std::fprintf(stderr, "Renderer::init failed: %s\n",
                     init.error().message.c_str());
        ++gFailures;
        SDL_DestroyTexture(target);
        return;
    }

    const int cw = render.cellWidth();
    const int ch = render.cellHeight();
    CHECK(cw > 0 && ch > 0);
    if (cw <= 0 || ch <= 0) {
        render.shutdown();
        SDL_DestroyTexture(target);
        return;
    }
    const int cols = std::max(1, std::min(8, (kLogicalW - 6) / cw));
    const int rows = std::max(1, std::min(3, (kLogicalH - 4) / ch));
    const Rect paneRect{3, 2, cols * cw, rows * ch};

    CheckerScreen screen(cols, rows);
    PaneScene pane;
    pane.screen = &screen;
    pane.rect = paneRect;
    pane.cols = cols;
    pane.rows = rows;
    std::vector<PaneScene> panes{pane};

    FrameScene scene;
    scene.windowW = kLogicalW;
    scene.windowH = kLogicalH;
    scene.pixelScaleX = kScale;
    scene.pixelScaleY = kScale;
    scene.panes = std::span<const PaneScene>(panes);

    CHECK(SDL_SetRenderTarget(renderer, target));
    CHECK(setLogicalPresentation(renderer, kLogicalW, kLogicalH));
    SDL_FRect dst{};
    CHECK(SDL_GetRenderLogicalPresentationRect(renderer, &dst));
    CHECK(std::fabs(dst.w / kLogicalW - kScale) < 1e-4f);
    CHECK(std::fabs(dst.h / kLogicalH - kScale) < 1e-4f);

    // SDL's software renderer takes a rectangle shortcut for uniform textured
    // quads that computes the width as (right - left) in float and truncates
    // it; at 1.25x that can drop a pixel from the snapped right edge before
    // our geometry is checked. Wrapping forces the generic geometry path (the
    // same per-vertex transform the GPU renderers use) while sampling the same
    // in-range atlas pixel.
    CHECK(SDL_SetRenderTextureAddressMode(
        renderer, SDL_TEXTURE_ADDRESS_WRAP, SDL_TEXTURE_ADDRESS_WRAP));
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    render.draw(scene);
    render.draw(scene);  // second frame replays the cached snapped geometry
    CHECK(SDL_SetRenderTextureAddressMode(
        renderer, SDL_TEXTURE_ADDRESS_AUTO, SDL_TEXTURE_ADDRESS_AUTO));

    const std::vector<uint8_t> pixels =
        readTarget(renderer, kTargetW, kTargetH);

    const auto boundaryX = [&](int col) {
        return static_cast<int>(
            std::lround(static_cast<double>(paneRect.x + col * cw) * kScale));
    };
    const auto boundaryY = [&](int row) {
        return static_cast<int>(
            std::lround(static_cast<double>(paneRect.y + row * ch) * kScale));
    };
    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < cols; ++col) {
            const int x0 = boundaryX(col);
            const int x1 = boundaryX(col + 1);
            const int y0 = boundaryY(row);
            const int y1 = boundaryY(row + 1);
            // Every backing pixel inside the snapped cell must belong to that
            // cell: a gap reads the base background, an overlap reads the
            // later neighbour.
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    checkCellColor(pixels, kTargetW, x, y, col, row,
                                   "fractional grid");
                }
            }
        }
    }

    SDL_SetRenderClipRect(renderer, nullptr);
    CHECK(SDL_SetRenderTarget(renderer, nullptr));
    render.shutdown();
    SDL_DestroyTexture(target);
}

// The window's logical size is in points while the backing store is in whole
// pixels. At 125% a 994x602 point window is 1243x753 pixels, so the per-axis
// ratios differ by a fraction of a pixel. The logical presentation must cover
// every backing pixel: LETTERBOX scaled uniformly and truncated its destination
// rect to 1243x752 at y=0.5, leaving the last physical row outside the logical
// area where the corner mask and frame opacity never reached it.
void testLogicalPresentationCoversBackingStore(SDL_Renderer* renderer) {
    constexpr int kLogicalW = 994;
    constexpr int kLogicalH = 602;
    constexpr int kTargetW = 1243;
    constexpr int kTargetH = 753;

    SDL_Texture* target =
        SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                          SDL_TEXTUREACCESS_TARGET, kTargetW, kTargetH);
    CHECK(target != nullptr);
    if (!target) return;

    CHECK(SDL_SetRenderTarget(renderer, target));
    CHECK(setLogicalPresentation(renderer, kLogicalW, kLogicalH));
    SDL_FRect dst{};
    CHECK(SDL_GetRenderLogicalPresentationRect(renderer, &dst));
    CHECK(dst.x == 0.0f && dst.y == 0.0f);
    CHECK(dst.w == static_cast<float>(kTargetW));
    CHECK(dst.h == static_cast<float>(kTargetH));

    // A full logical fill must reach the last backing row and column too.
    SDL_SetRenderDrawColor(renderer, 0, 0, 255, 255);
    SDL_RenderClear(renderer);
    SDL_SetRenderDrawColor(renderer, 30, 30, 46, 255);
    const SDL_FRect full{0.0f, 0.0f, static_cast<float>(kLogicalW),
                         static_cast<float>(kLogicalH)};
    SDL_RenderFillRect(renderer, &full);
    SDL_FlushRenderer(renderer);
    SDL_Surface* raw = SDL_RenderReadPixels(renderer, nullptr);
    CHECK(raw != nullptr);
    if (raw) {
        SDL_Surface* converted =
            SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32);
        SDL_DestroySurface(raw);
        CHECK(converted != nullptr);
        if (converted) {
            CHECK(converted->w == kTargetW && converted->h == kTargetH);
            if (converted->w == kTargetW && converted->h == kTargetH &&
                SDL_LockSurface(converted)) {
                const auto* pixels =
                    static_cast<const uint8_t*>(converted->pixels);
                const size_t offset =
                    static_cast<size_t>(kTargetH - 1) *
                        static_cast<size_t>(converted->pitch) +
                    static_cast<size_t>(kTargetW - 1) * 4u;
                CHECK(pixels[offset] == 30 && pixels[offset + 1] == 30 &&
                      pixels[offset + 2] == 46);
                SDL_UnlockSurface(converted);
            }
            SDL_DestroySurface(converted);
        }
    }

    CHECK(SDL_SetRenderLogicalPresentation(renderer, 0, 0,
                                           SDL_LOGICAL_PRESENTATION_DISABLED));
    CHECK(SDL_SetRenderTarget(renderer, nullptr));
    SDL_DestroyTexture(target);
}

}  // namespace

int main() {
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
        SDL_CreateWindow("popterm-render-anim-tests", 200, 100,
                         SDL_WINDOW_HIDDEN);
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

    testOuterClipSurvivesPanes(renderer);
    testAttentionBorderPaints(renderer);
    testWindowEffectsCapability(renderer);
    testContentHiddenAndLayerReuse(renderer);
    testFractionalScaleGridAlignment(renderer);
    testLogicalPresentationCoversBackingStore(renderer);

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all render animation tests passed\n");
    return EXIT_SUCCESS;
}
