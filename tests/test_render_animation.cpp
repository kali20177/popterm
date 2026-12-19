// Renderer animation-path checks under SDL's dummy video driver.
//
// The pure rectangle/opacity rules are covered by test_painters.cpp. This
// test covers the part that needs a real SDL_Renderer: Renderer::draw keeps a
// caller-set outer clip (wipe reveal / crt tube band) across per-pane clips,
// so overlays and the placeholder after the scene stay inside the reveal.
#include <SDL3/SDL.h>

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
    // No-op requests succeed even without custom blend support.
    CHECK(render.applyWindowEffects(64, 32, 1.0f, 0));
    render.shutdown();
    CHECK(!render.windowEffectsSupported());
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
