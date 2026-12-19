// ImagePainter smoke test under SDL's dummy video driver.
//
// The parser and engine are covered without SDL by test_graphics.cpp and
// test_term.cpp. This file covers the one thing only a real SDL_Renderer can:
// a kitty image reaches a texture and the destination pixels are the image
// colour, including the z order and a same-id re-transmit.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/GridGeometry.h"
#include "render/ImagePainter.h"
#include "term/Graphics.h"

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

// Minimal ScreenView: just enough for ImagePainter, which only reads cols(),
// rows(), graphics() and graphic().
class MockScreen final : public ScreenView {
public:
    int cols() const override { return 8; }
    int rows() const override { return 8; }
    Cell cell(int, int) const override { return Cell{}; }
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

    // Standing in for VTermEngine: the painter compares this with the screen
    // pointer to notice a new engine at the same address.
    uint64_t graphicsEpoch() const override { return epoch; }

    std::span<const GraphicPlacement> graphics() const override {
        return placements;
    }
    const GraphicImage* graphic(uint32_t id) const override {
        const auto it = images.find(id);
        return it == images.end() ? nullptr : &it->second;
    }

    std::vector<GraphicPlacement> placements;
    std::unordered_map<uint32_t, GraphicImage> images;
    uint64_t epoch = 0;
};

GraphicImage solidImage(uint32_t id, uint8_t r, uint8_t g, uint8_t b,
                        uint64_t serial) {
    GraphicImage image;
    image.id = id;
    image.width = 2;
    image.height = 2;
    image.serial = serial;
    image.rgba = {r, g, b, 255, r, g, b, 255, r, g, b, 255, r, g, b, 255};
    return image;
}

void checkRed(const std::vector<uint8_t>& pixels, int width, int x, int y,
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
    const uint8_t* pixel = &pixels[offset];
    if (pixel[0] != r || pixel[1] != g || pixel[2] != b) {
        std::fprintf(stderr,
                     "pixel(%d,%d): expected %u,%u,%u got %u,%u,%u\n", x, y, r,
                     g, b, pixel[0], pixel[1], pixel[2]);
        ++gFailures;
    }
}

// Copies the current render target into RGBA8888 rows. SDL returns a surface
// in the renderer's own format, so convert before indexing pixels.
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
    pixels.resize(static_cast<size_t>(width) * static_cast<size_t>(height) *
                  4u);
    if (!SDL_LockSurface(converted)) {
        ++gFailures;
        SDL_DestroySurface(converted);
        return pixels;
    }
    const auto* source = static_cast<const uint8_t*>(converted->pixels);
    for (int y = 0; y < height; ++y) {
        std::memcpy(&pixels[static_cast<size_t>(y) *
                            static_cast<size_t>(width) * 4u],
                    source + static_cast<size_t>(y) *
                                 static_cast<size_t>(converted->pitch),
                    static_cast<size_t>(width) * 4u);
    }
    SDL_UnlockSurface(converted);
    SDL_DestroySurface(converted);
    return pixels;
}

void testImageReachesTexture(SDL_Renderer* renderer) {
    SDL_Texture* target =
        SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                          SDL_TEXTUREACCESS_TARGET, 64, 64);
    CHECK(target != nullptr);
    if (!target) return;

    MockScreen screen;
    screen.images[1] = solidImage(1, 255, 0, 0, 1);
    screen.placements.push_back(
        GraphicPlacement{1, 1, 1, 2, 2, 0, true});

    CHECK(SDL_SetRenderTarget(renderer, target));
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);

    PaneScene pane;
    pane.screen = &screen;
    pane.rect = Rect{0, 0, 64, 64};
    pane.cols = 8;
    pane.rows = 8;
    pane.graphics = screen.graphics();
    const GridGeometry grid = GridGeometry::compute(64, 64, 8, 8, 0, 0);

    ImagePainter painter;
    painter.paint(renderer, pane, grid);

    std::vector<uint8_t> pixels = readTarget(renderer, 64, 64);
    // Placement covers cells (1,1)..(2,2) => pixels 8..23.
    checkRed(pixels, 64, 10, 10, 255, 0, 0);
    checkRed(pixels, 64, 22, 22, 255, 0, 0);
    // Outside the placement the black clear remains.
    checkRed(pixels, 64, 2, 2, 0, 0, 0);

    // Same image id, new pixels: the serial forces the texture to be rebuilt.
    screen.images[1] = solidImage(1, 0, 255, 0, 2);
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    painter.paint(renderer, pane, grid);
    pixels = readTarget(renderer, 64, 64);
    checkRed(pixels, 64, 12, 12, 0, 255, 0);

    // z order: a higher-z image at the same cell wins.
    screen.images[2] = solidImage(2, 0, 0, 255, 1);
    screen.placements.clear();
    screen.placements.push_back(
        GraphicPlacement{2, 1, 1, 2, 2, 5, true});
    screen.placements.push_back(
        GraphicPlacement{1, 1, 1, 2, 2, 1, true});
    pane.graphics = screen.graphics();
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    painter.paint(renderer, pane, grid);
    pixels = readTarget(renderer, 64, 64);
    checkRed(pixels, 64, 12, 12, 0, 0, 255);

    // Empty placements release the cache without drawing or crashing.
    screen.placements.clear();
    pane.graphics = screen.graphics();
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    painter.paint(renderer, pane, grid);
    painter.shutdown();

    CHECK(SDL_SetRenderTarget(renderer, nullptr));
    SDL_DestroyTexture(target);
}

// A new engine can reuse a closed tab's ScreenView address, and its image ids
// and serials restart from the same values. The painter must therefore compare
// ScreenView::graphicsEpoch() as well as the pointer: otherwise the red texture
// cached for image 1/serial 1 would satisfy the new engine's image and paint
// stale pixels.
void testEpochInvalidatesCache(SDL_Renderer* renderer) {
    SDL_Texture* target =
        SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                          SDL_TEXTUREACCESS_TARGET, 64, 64);
    CHECK(target != nullptr);
    if (!target) return;

    MockScreen screen;
    screen.images[1] = solidImage(1, 255, 0, 0, 1);
    screen.placements.push_back(
        GraphicPlacement{1, 1, 1, 2, 2, 0, true});

    PaneScene pane;
    pane.screen = &screen;
    pane.rect = Rect{0, 0, 64, 64};
    pane.cols = 8;
    pane.rows = 8;
    pane.graphics = screen.graphics();
    const GridGeometry grid = GridGeometry::compute(64, 64, 8, 8, 0, 0);

    ImagePainter painter;
    CHECK(SDL_SetRenderTarget(renderer, target));
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    painter.paint(renderer, pane, grid);
    std::vector<uint8_t> pixels = readTarget(renderer, 64, 64);
    checkRed(pixels, 64, 10, 10, 255, 0, 0);

    // Same address, same image id and serial, different pixels: only the
    // engine epoch changed, as when the closed tab's engine is re-created.
    screen.images[1] = solidImage(1, 0, 0, 255, 1);
    screen.epoch = 1;
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    painter.paint(renderer, pane, grid);
    pixels = readTarget(renderer, 64, 64);
    checkRed(pixels, 64, 10, 10, 0, 0, 255);

    painter.shutdown();
    CHECK(SDL_SetRenderTarget(renderer, nullptr));
    SDL_DestroyTexture(target);
}

// SDL_UpdateTexture copies height * (width * 4) bytes from image.rgba, so a
// decoded buffer shorter than width*height*4 would be read out of bounds (and
// a width whose pitch overflows int cannot be passed at all). Both are skipped
// before any SDL texture call, without stopping a valid image in the frame.
void testShortImageBufferIsSkipped(SDL_Renderer* renderer) {
    SDL_Texture* target =
        SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                          SDL_TEXTUREACCESS_TARGET, 64, 64);
    CHECK(target != nullptr);
    if (!target) return;

    MockScreen screen;
    GraphicImage shortImage;
    shortImage.id = 1;
    shortImage.width = 2;
    shortImage.height = 2;
    shortImage.serial = 1;
    shortImage.rgba = {1, 2, 3, 4};  // 2x2 RGBA needs 16 bytes
    screen.images[1] = shortImage;
    screen.images[2] = solidImage(2, 0, 255, 0, 1);

    GraphicImage overflowingPitch;
    overflowingPitch.id = 3;
    overflowingPitch.width = std::numeric_limits<int>::max();
    overflowingPitch.height = 1;
    overflowingPitch.serial = 1;
    screen.images[3] = overflowingPitch;

    screen.placements.push_back(
        GraphicPlacement{1, 1, 1, 2, 2, 0, true});
    screen.placements.push_back(
        GraphicPlacement{2, 4, 4, 2, 2, 0, true});
    screen.placements.push_back(
        GraphicPlacement{3, 0, 0, 1, 1, 0, true});

    PaneScene pane;
    pane.screen = &screen;
    pane.rect = Rect{0, 0, 64, 64};
    pane.cols = 8;
    pane.rows = 8;
    pane.graphics = screen.graphics();
    const GridGeometry grid = GridGeometry::compute(64, 64, 8, 8, 0, 0);

    ImagePainter painter;
    CHECK(SDL_SetRenderTarget(renderer, target));
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    painter.paint(renderer, pane, grid);
    const std::vector<uint8_t> pixels = readTarget(renderer, 64, 64);

    // The short and overflowing images were skipped; the valid one painted.
    checkRed(pixels, 64, 10, 10, 0, 0, 0);
    checkRed(pixels, 64, 2, 2, 0, 0, 0);
    checkRed(pixels, 64, 40, 40, 0, 255, 0);

    painter.shutdown();
    CHECK(SDL_SetRenderTarget(renderer, nullptr));
    SDL_DestroyTexture(target);
}

// Per-pane texture budget evicts least-recently-used textures, keeps the
// currently drawn texture, and releases everything when the image/placement
// or visible pane disappears.
void testTextureBudgetLruAndCleanup(SDL_Renderer* renderer) {
    SDL_Texture* target =
        SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                          SDL_TEXTUREACCESS_TARGET, 64, 64);
    CHECK(target != nullptr);
    if (!target) return;

    MockScreen screen;
    screen.images[1] = solidImage(1, 255, 0, 0, 1);
    screen.images[2] = solidImage(2, 0, 255, 0, 1);
    screen.images[3] = solidImage(3, 0, 0, 255, 1);
    screen.placements.push_back(GraphicPlacement{1, 0, 0, 2, 2, 0, true});
    screen.placements.push_back(GraphicPlacement{2, 2, 0, 2, 2, 0, true});
    screen.placements.push_back(GraphicPlacement{3, 4, 0, 2, 2, 0, true});

    PaneScene pane;
    pane.screen = &screen;
    pane.rect = Rect{0, 0, 64, 64};
    pane.cols = 8;
    pane.rows = 8;
    pane.graphics = screen.graphics();
    const GridGeometry grid = GridGeometry::compute(64, 64, 8, 8, 0, 0);

    ImageTextureCacheLimits limits;
    limits.maxTexturesPerPane = 2;
    limits.maxBytesPerPane = 32;   // two 2x2 RGBA textures
    limits.maxTotalTextures = 4;
    limits.maxTotalBytes = 64;
    ImagePainter painter(limits);

    CHECK(SDL_SetRenderTarget(renderer, target));
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    painter.paint(renderer, pane, grid);
    ImageTextureCacheStats stats = painter.stats();
    CHECK(stats.textures == 2);
    CHECK(stats.bytes <= 32);
    CHECK(stats.bytes == 32);

    // Deleting the images and placements reconciles the cache to empty; the
    // next frame draws nothing rather than referencing a destroyed texture.
    screen.images.clear();
    screen.placements.clear();
    pane.graphics = screen.graphics();
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    painter.paint(renderer, pane, grid);
    stats = painter.stats();
    CHECK(stats.textures == 0);
    CHECK(stats.bytes == 0);
    const std::vector<uint8_t> pixels = readTarget(renderer, 64, 64);
    checkRed(pixels, 64, 4, 4, 0, 0, 0);

    // An alternate-screen switch clears the engine's images/placements: the
    // cached texture must be released on the next paint.
    screen.images[1] = solidImage(1, 255, 0, 0, 1);
    screen.placements.push_back(GraphicPlacement{1, 0, 0, 2, 2, 0, true});
    pane.graphics = screen.graphics();
    painter.paint(renderer, pane, grid);
    CHECK(painter.stats().textures == 1);
    screen.images.clear();
    screen.placements.clear();
    pane.graphics = screen.graphics();
    painter.paint(renderer, pane, grid);
    CHECK(painter.stats().textures == 0);

    // Closing/hiding the pane: beginFrame with no visible panes or an empty
    // placement list on a still-visible screen releases the texture.
    screen.images[1] = solidImage(1, 255, 0, 0, 1);
    screen.placements.push_back(GraphicPlacement{1, 0, 0, 2, 2, 0, true});
    pane.graphics = screen.graphics();
    painter.paint(renderer, pane, grid);
    CHECK(painter.stats().textures == 1);
    painter.beginFrame({});
    CHECK(painter.stats().textures == 0);
    CHECK(painter.stats().bytes == 0);

    painter.paint(renderer, pane, grid);
    CHECK(painter.stats().textures == 1);
    painter.releaseScreen(&screen);
    CHECK(painter.stats().textures == 0);

    painter.paint(renderer, pane, grid);
    CHECK(painter.stats().textures == 1);
    painter.shutdown();
    CHECK(painter.stats().textures == 0);
    CHECK(painter.stats().bytes == 0);

    CHECK(SDL_SetRenderTarget(renderer, nullptr));
    SDL_DestroyTexture(target);
}

// Global texture budget spans panes and evicts the oldest pane's texture when
// another pane needs the room. Per-pane budgets stay independent.
void testTextureGlobalBudgetAcrossPanes(SDL_Renderer* renderer) {
    SDL_Texture* target =
        SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                          SDL_TEXTUREACCESS_TARGET, 64, 64);
    CHECK(target != nullptr);
    if (!target) return;

    MockScreen a;
    MockScreen b;
    b.epoch = 1;
    a.images[1] = solidImage(1, 255, 0, 0, 1);
    b.images[1] = solidImage(1, 0, 0, 255, 1);
    a.placements.push_back(GraphicPlacement{1, 0, 0, 2, 2, 0, true});
    b.placements.push_back(GraphicPlacement{1, 0, 0, 2, 2, 0, true});

    PaneScene paneA;
    paneA.screen = &a;
    paneA.rect = Rect{0, 0, 64, 64};
    paneA.cols = 8;
    paneA.rows = 8;
    paneA.graphics = a.graphics();
    PaneScene paneB = paneA;
    paneB.screen = &b;
    paneB.graphics = b.graphics();
    const GridGeometry grid = GridGeometry::compute(64, 64, 8, 8, 0, 0);

    ImageTextureCacheLimits limits;
    limits.maxTexturesPerPane = 2;
    limits.maxBytesPerPane = 32;
    limits.maxTotalTextures = 4;
    limits.maxTotalBytes = 24;  // 1.5 2x2 textures: only one pane fits
    ImagePainter painter(limits);

    CHECK(SDL_SetRenderTarget(renderer, target));
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    painter.paint(renderer, paneA, grid);
    CHECK(painter.stats().textures == 1);
    CHECK(painter.stats().bytes == 16);

    painter.paint(renderer, paneB, grid);
    const ImageTextureCacheStats stats = painter.stats();
    CHECK(stats.textures == 1);
    CHECK(stats.bytes == 16);

    // The retained texture is B's blue one: repaint B and check pixels.
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    painter.paint(renderer, paneB, grid);
    const std::vector<uint8_t> pixels = readTarget(renderer, 64, 64);
    checkRed(pixels, 64, 4, 4, 0, 0, 255);

    painter.shutdown();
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
        SDL_CreateWindow("popterm-image-tests", 64, 64, SDL_WINDOW_HIDDEN);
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

    testImageReachesTexture(renderer);
    testEpochInvalidatesCache(renderer);
    testShortImageBufferIsSkipped(renderer);
    testTextureBudgetLruAndCleanup(renderer);
    testTextureGlobalBudgetAcrossPanes(renderer);

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all image tests passed\n");
    return EXIT_SUCCESS;
}
