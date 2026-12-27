// Glyph atlas growth, re-packing, bounded caches and the rendering paths that
// depend on them (white texel, colour emoji, combining clusters, snapping).
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/GridGeometry.h"
#include "core/Types.h"
#include "render/FontProvider.h"
#include "render/GlyphAtlas.h"
#include "render/Painter.h"
#include "render/Renderer.h"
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

class ScriptScreen final : public ScreenView {
public:
    ScriptScreen(int cols, int rows) : cols_(cols), rows_(rows) {
        cells_.assign(static_cast<size_t>(cols) * rows, Cell{});
        clusters_.resize(static_cast<size_t>(cols) * rows);
    }

    void set(int x, int y, uint32_t cp, uint32_t flags = 1) {
        if (x < 0 || y < 0 || x >= cols_ || y >= rows_) return;
        Cell& c = cells_[index(x, y)];
        c.cp = cp;
        c.flags = flags;
        c.fg = Color::defaultFg();
        c.bg = Color::defaultBg();
        clusters_[index(x, y)].clear();
    }

    void setCluster(int x, int y, std::vector<uint32_t> cps) {
        if (x < 0 || y < 0 || x >= cols_ || y >= rows_) return;
        set(x, y, cps.empty() ? ' ' : cps.front(), 1);
        clusters_[index(x, y)] = std::move(cps);
    }

    int cols() const override { return cols_; }
    int rows() const override { return rows_; }
    Cell cell(int x, int y) const override {
        if (x < 0 || y < 0 || x >= cols_ || y >= rows_) return Cell{};
        return cells_[index(x, y)];
    }
    std::span<const uint32_t> cellCluster(int x, int y) const override {
        if (x < 0 || y < 0 || x >= cols_ || y >= rows_) return {};
        return clusters_[index(x, y)];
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
    size_t index(int x, int y) const {
        return static_cast<size_t>(y) * static_cast<size_t>(cols_) +
               static_cast<size_t>(x);
    }

    int cols_;
    int rows_;
    std::vector<Cell> cells_;
    std::vector<std::vector<uint32_t>> clusters_;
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
    pixels.resize(static_cast<size_t>(width) *
                  static_cast<size_t>(height) * 4u);
    if (!SDL_LockSurface(converted)) {
        ++gFailures;
        SDL_DestroySurface(converted);
        return pixels;
    }
    const auto* source = static_cast<const uint8_t*>(converted->pixels);
    for (int y = 0; y < height; ++y) {
        std::memcpy(
            &pixels[static_cast<size_t>(y) * static_cast<size_t>(width) * 4u],
                    source + static_cast<size_t>(y) *
                                 static_cast<size_t>(converted->pitch),
                    static_cast<size_t>(width) * 4u);
    }
    SDL_UnlockSurface(converted);
    SDL_DestroySurface(converted);
    return pixels;
}

SDL_Texture* makeTarget(SDL_Renderer* renderer, int width, int height) {
    return SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                             SDL_TEXTUREACCESS_TARGET, width, height);
}

std::vector<uint8_t> renderScene(SDL_Renderer* renderer, Renderer& target,
                                 SDL_Texture* texture, const FrameScene& scene,
                                 int width, int height) {
    CHECK(SDL_SetRenderTarget(renderer, texture));
    CHECK(SDL_SetRenderClipRect(renderer, nullptr));
    target.draw(scene);
    std::vector<uint8_t> pixels = readTarget(renderer, width, height);
    CHECK(SDL_SetRenderTarget(renderer, nullptr));
    return pixels;
}

bool samePixels(const std::vector<uint8_t>& a,
                const std::vector<uint8_t>& b, const char* what) {
    if (a.size() != b.size()) {
        std::fprintf(stderr, "%s: size mismatch %zu vs %zu\n", what, a.size(),
                     b.size());
        return false;
    }
    if (a == b) return true;
    size_t diff = 0;
    size_t first = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i] != b[i]) {
            if (diff == 0) first = i;
            ++diff;
        }
    }
    std::fprintf(stderr, "%s: %zu byte(s) differ (first at %zu)\n", what,
                 diff, first);
    return false;
}

// One pane fills the scene with `screen` at the font's grid.
struct SceneHolder {
    PaneScene pane;
    std::vector<PaneScene> panes;
};

FrameScene sceneFor(ScriptScreen& screen, SceneHolder& holder, Renderer& render,
                    int width, int height, int* outCols = nullptr,
                    int* outRows = nullptr) {
    const int cw = render.cellWidth();
    const int ch = render.cellHeight();
    const int cols =
        std::min(screen.cols(), std::max(1, width / std::max(1, cw)));
    const int rows =
        std::min(screen.rows(), std::max(1, height / std::max(1, ch)));
    holder.pane.screen = &screen;
    holder.pane.rect = Rect{0, 0, cols * cw, rows * ch};
    holder.pane.cols = cols;
    holder.pane.rows = rows;
    holder.panes.assign(1, holder.pane);
    if (outCols) *outCols = cols;
    if (outRows) *outRows = rows;

    FrameScene scene;
    scene.windowW = width;
    scene.windowH = height;
    scene.panes = std::span<const PaneScene>(holder.panes);
    return scene;
}

void testGlyphAtlasPackingAndReset(SDL_Renderer* renderer) {
    SDL_Texture* texture = SDL_CreateTexture(
        renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 16, 16);
    CHECK(texture != nullptr);
    if (!texture) return;

    GlyphAtlas atlas;
    CHECK(atlas.init(texture, 16));
    CHECK(!atlas.full());

    std::vector<uint8_t> coverage(16u * 16u, 200);
    AtlasRect rect;
    CHECK(atlas.insert(16, 16, coverage.data(), 16, &rect));
    CHECK(rect.x == 0 && rect.y == 0 && rect.w == 16 && rect.h == 16);
    CHECK(atlas.full());

    // A full atlas refuses the next insert until reset() reclaims the shelves.
    AtlasRect refused;
    CHECK(!atlas.insert(1, 1, coverage.data(), 1, &refused));
    CHECK(!refused.valid());

    atlas.reset();
    CHECK(!atlas.full());
    AtlasRect again;
    CHECK(atlas.insert(4, 4, coverage.data(), 4, &again));
    CHECK(again.valid());
    CHECK(again.x >= 0 && again.y >= 0 && again.x + again.w <= 16 &&
          again.y + again.h <= 16);

    // Colour RGBA insertion uses the same shelf packer.
    atlas.reset();
    std::vector<uint8_t> rgba(4u * 4u * 4u, 255);
    AtlasRect color;
    CHECK(atlas.insertRGBA(4, 4, rgba.data(), 4 * 4, &color));
    CHECK(color.valid());

    atlas.shutdown();
    SDL_DestroyTexture(texture);
}

void testRendererGrowsAndKeepsFrameCorrect(SDL_Renderer* renderer) {
    constexpr int kWidth = 460;
    constexpr int kHeight = 120;
    SDL_Texture* targetSmall = makeTarget(renderer, kWidth, kHeight);
    SDL_Texture* targetRef = makeTarget(renderer, kWidth, kHeight);
    CHECK(targetSmall != nullptr && targetRef != nullptr);
    if (!targetSmall || !targetRef) {
        if (targetSmall) SDL_DestroyTexture(targetSmall);
        if (targetRef) SDL_DestroyTexture(targetRef);
        return;
    }

    FontSpec smallSpec;
    smallSpec.atlasSize = 64;
    smallSpec.maxAtlasSize = 512;
    FontSpec refSpec = smallSpec;
    refSpec.atlasSize = 1024;
    refSpec.maxAtlasSize = 1024;

    const Theme theme = makeDefaultTheme();
    Renderer small;
    Renderer reference;
    const auto smallInit = small.init(renderer, smallSpec, theme);
    const auto refInit = reference.init(renderer, refSpec, theme);
    CHECK(smallInit.has_value());
    CHECK(refInit.has_value());
    if (!smallInit || !refInit) {
        SDL_DestroyTexture(targetSmall);
        SDL_DestroyTexture(targetRef);
        return;
    }
    CHECK(small.atlasSize() == 64);
    CHECK(reference.atlasSize() == 1024);

    // Enough distinct ASCII + Latin-1 glyphs to overflow 64x64, but fit the
    // reference atlas easily. Include solid chrome (attention border) so the
    // white texel is part of the pixel comparison.
    ScriptScreen screen(52, 4);
    uint32_t cp = 33;
    for (int y = 0; y < screen.rows(); ++y) {
        for (int x = 0; x < screen.cols(); ++x) {
            screen.set(x, y, cp);
            ++cp;
            if (cp == 127) cp = 0x00A1;
        }
    }
    SceneHolder holderSmall;
    SceneHolder holderRef;
    FrameScene sceneSmall = sceneFor(screen, holderSmall, small, kWidth,
                                     kHeight);
    FrameScene sceneRef = sceneFor(screen, holderRef, reference, kWidth,
                                   kHeight);
    sceneSmall.attention = 1.0f;
    sceneRef.attention = 1.0f;

    const auto pixelsSmall =
        renderScene(renderer, small, targetSmall, sceneSmall, kWidth, kHeight);
    const auto pixelsRef =
        renderScene(renderer, reference, targetRef, sceneRef, kWidth, kHeight);
    CHECK(samePixels(pixelsSmall, pixelsRef, "growth frame 1"));
    CHECK(small.atlasSize() > 64);
    CHECK(small.atlasSize() <= 512);

    // Subsequent frames must stay correct after growth, including a frame
    // whose glyphs are requested in a different order.
    ScriptScreen next(52, 4);
    for (int y = 0; y < next.rows(); ++y) {
        for (int x = 0; x < next.cols(); ++x) {
            next.set(
                x, y, static_cast<uint32_t>(126 - (y * next.cols() + x) % 90));
        }
    }
    SceneHolder holderSmall2;
    SceneHolder holderRef2;
    FrameScene nextSmall = sceneFor(next, holderSmall2, small, kWidth, kHeight);
    FrameScene nextRef = sceneFor(next, holderRef2, reference, kWidth, kHeight);
    const auto nextPixelsSmall = renderScene(renderer, small, targetSmall,
                                             nextSmall, kWidth, kHeight);
    const auto nextPixelsRef =
        renderScene(renderer, reference, targetRef, nextRef, kWidth, kHeight);
    CHECK(samePixels(nextPixelsSmall, nextPixelsRef, "growth frame 2"));

    small.shutdown();
    reference.shutdown();
    SDL_DestroyTexture(targetSmall);
    SDL_DestroyTexture(targetRef);
}

void testRendererRepacksAtMaxSize(SDL_Renderer* renderer) {
    constexpr int kWidth = 300;
    constexpr int kHeight = 120;
    SDL_Texture* targetSmall = makeTarget(renderer, kWidth, kHeight);
    SDL_Texture* targetRef = makeTarget(renderer, kWidth, kHeight);
    CHECK(targetSmall != nullptr && targetRef != nullptr);
    if (!targetSmall || !targetRef) {
        if (targetSmall) SDL_DestroyTexture(targetSmall);
        if (targetRef) SDL_DestroyTexture(targetRef);
        return;
    }

    FontSpec smallSpec;
    smallSpec.px = 30;
    smallSpec.atlasSize = 64;
    smallSpec.maxAtlasSize = 64;
    FontSpec refSpec = smallSpec;
    refSpec.atlasSize = 512;
    refSpec.maxAtlasSize = 512;

    const Theme theme = makeDefaultTheme();
    Renderer small;
    Renderer reference;
    const auto smallInit = small.init(renderer, smallSpec, theme);
    const auto refInit = reference.init(renderer, refSpec, theme);
    CHECK(smallInit.has_value());
    CHECK(refInit.has_value());
    if (!smallInit || !refInit) {
        SDL_DestroyTexture(targetSmall);
        SDL_DestroyTexture(targetRef);
        return;
    }
    CHECK(small.atlasSize() == 64);

    // Frame 1 fills most of the 64x64 atlas with glyphs that are not used in
    // frame 2. Frame 2 needs only two new glyphs, which fit after a re-pack
    // but cannot fit next to frame 1's stale pixels.
    ScriptScreen first(8, 2);
    const char* oldChars = "0123456789!?";
    const int oldLen = static_cast<int>(std::strlen(oldChars));
    for (int i = 0; i < oldLen; ++i) {
        first.set(
            i % first.cols(), i / first.cols(),
            static_cast<uint32_t>(static_cast<unsigned char>(oldChars[i])));
    }
    SceneHolder holderFirst;
    FrameScene firstScene =
        sceneFor(first, holderFirst, small, kWidth, kHeight);
    (void)renderScene(renderer, small, targetSmall, firstScene, kWidth,
                      kHeight);

    ScriptScreen second(4, 1);
    second.set(0, 0, 'M');
    second.set(1, 0, 'W');
    second.set(2, 0, 'M', static_cast<uint32_t>(1 | kCellUnderline));
    SceneHolder holderSmall;
    SceneHolder holderRef;
    FrameScene sceneSmall =
        sceneFor(second, holderSmall, small, kWidth, kHeight);
    FrameScene sceneRef =
        sceneFor(second, holderRef, reference, kWidth, kHeight);
    sceneSmall.attention = 0.6f;
    sceneRef.attention = 0.6f;

    const auto pixelsSmall =
        renderScene(renderer, small, targetSmall, sceneSmall, kWidth, kHeight);
    const auto pixelsRef =
        renderScene(renderer, reference, targetRef, sceneRef, kWidth, kHeight);
    CHECK(samePixels(pixelsSmall, pixelsRef, "repack frame 2"));
    CHECK(small.atlasSize() == 64);

    // A later frame using both old and new glyphs must also remain correct.
    ScriptScreen third(6, 1);
    third.set(0, 0, 'M');
    third.set(1, 0, 'W');
    third.set(2, 0, '0');
    third.set(3, 0, '9');
    third.set(4, 0, '?');
    SceneHolder holderSmall3;
    SceneHolder holderRef3;
    FrameScene thirdSmall =
        sceneFor(third, holderSmall3, small, kWidth, kHeight);
    FrameScene thirdRef =
        sceneFor(third, holderRef3, reference, kWidth, kHeight);
    const auto thirdPixelsSmall = renderScene(renderer, small, targetSmall,
                                              thirdSmall, kWidth, kHeight);
    const auto thirdPixelsRef =
        renderScene(renderer, reference, targetRef, thirdRef, kWidth, kHeight);
    CHECK(samePixels(thirdPixelsSmall, thirdPixelsRef, "repack frame 3"));
    CHECK(small.atlasSize() == 64);

    small.shutdown();
    reference.shutdown();
    SDL_DestroyTexture(targetSmall);
    SDL_DestroyTexture(targetRef);
}

void testColorEmojiAndCombiningClusters(SDL_Renderer* renderer) {
    FontSpec probeSpec;
    FontProvider probe;
    const auto probeInit = probe.init(probeSpec);
    CHECK(probeInit.has_value());
    if (!probeInit) return;

    bool hasColorEmoji = false;
    GlyphBitmap emojiBitmap;
    if (probe.hasGlyph(0x1F600)) {
        hasColorEmoji = probe.rasterize(0x1F600, 0, probe.cellWidth() * 2,
                                        probe.ascent(), &emojiBitmap) &&
                        emojiBitmap.color;
    }
    const bool hasCombining = probe.hasGlyph(0x0301);
    if (!hasColorEmoji) std::printf("skip: no colour emoji font installed\n");
    if (!hasCombining) std::printf("skip: no combining acute installed\n");

    constexpr int kWidth = 420;
    constexpr int kHeight = 80;
    SDL_Texture* targetSmall = makeTarget(renderer, kWidth, kHeight);
    SDL_Texture* targetRef = makeTarget(renderer, kWidth, kHeight);
    CHECK(targetSmall != nullptr && targetRef != nullptr);
    if (!targetSmall || !targetRef) {
        if (targetSmall) SDL_DestroyTexture(targetSmall);
        if (targetRef) SDL_DestroyTexture(targetRef);
        return;
    }

    FontSpec smallSpec;
    smallSpec.atlasSize = 64;
    smallSpec.maxAtlasSize = 512;
    FontSpec refSpec = smallSpec;
    refSpec.atlasSize = 1024;
    refSpec.maxAtlasSize = 1024;
    const Theme theme = makeDefaultTheme();
    Renderer small;
    Renderer reference;
    const auto smallInit = small.init(renderer, smallSpec, theme);
    const auto refInit = reference.init(renderer, refSpec, theme);
    CHECK(smallInit.has_value());
    CHECK(refInit.has_value());
    if (!smallInit || !refInit) {
        SDL_DestroyTexture(targetSmall);
        SDL_DestroyTexture(targetRef);
        return;
    }

    ScriptScreen screen(32, 3);
    uint32_t cp = 'A';
    for (int x = 0; x < 22; ++x) {
        screen.set(x, 0, cp++);
        if (cp > 'Z') cp = 'a';
    }
    int col = 0;
    if (hasCombining) {
        screen.setCluster(col++, 1, {'e', 0x0301});
        screen.setCluster(col++, 1, {'e', 0x0308});
        screen.setCluster(col++, 1, {'a', 0x0301, 0x0308});
    }
    if (hasColorEmoji) {
        screen.set(col, 2, 0x1F600, 2);
        screen.set(col + 1, 2, ' ', static_cast<uint32_t>(1 | kCellWideRight));
        col += 2;
    }
    for (int x = col; x < 20; ++x) {
        screen.set(x, 2, static_cast<uint32_t>('0' + x % 10));
    }

    SceneHolder holderSmall;
    SceneHolder holderRef;
    FrameScene sceneSmall =
        sceneFor(screen, holderSmall, small, kWidth, kHeight);
    FrameScene sceneRef =
        sceneFor(screen, holderRef, reference, kWidth, kHeight);
    const auto pixelsSmall =
        renderScene(renderer, small, targetSmall, sceneSmall, kWidth, kHeight);
    const auto pixelsRef =
        renderScene(renderer, reference, targetRef, sceneRef, kWidth, kHeight);
    CHECK(samePixels(pixelsSmall, pixelsRef, "emoji/cluster frame"));
    CHECK(small.atlasSize() > 64);

    // Colour glyph pixels must keep their own RGBA tint, not the vertex tint
    // (the cell foreground), after the atlas grew.
    if (hasColorEmoji) {
        const int cw = small.cellWidth();
        const int ch = small.cellHeight();
        const GridGeometry grid =
            GridGeometry::forPane(0, 0, cw, ch, screen.cols(), screen.rows());
        const int cellIndex = hasCombining ? 3 : 0;
        const int x0 = grid.gridLeft() + cellIndex * cw;
        const int y0 = grid.gridTop() + 2 * ch;
        bool colorful = false;
        for (int y = std::max(0, y0); y < std::min(kHeight, y0 + ch); ++y) {
            for (int x = std::max(0, x0);
                 x < std::min(kWidth, x0 + 2 * cw); ++x) {
                const size_t off =
                    (static_cast<size_t>(y) * kWidth + static_cast<size_t>(x)) *
                    4u;
                if (off + 4u > pixelsSmall.size()) continue;
                const uint8_t r = pixelsSmall[off + 0];
                const uint8_t g = pixelsSmall[off + 1];
                const uint8_t b = pixelsSmall[off + 2];
                const int maxC = std::max({r, g, b});
                const int minC = std::min({r, g, b});
                if (maxC - minC > 24) colorful = true;
            }
        }
        CHECK(colorful);
    }

    small.shutdown();
    reference.shutdown();
    SDL_DestroyTexture(targetSmall);
    SDL_DestroyTexture(targetRef);
}

void testRendererStartsSmallAtAllDensities(SDL_Renderer* renderer) {
    const Theme theme = makeDefaultTheme();
    for (const float scale : {1.0f, 1.25f, 2.0f}) {
        FontSpec spec;
        spec.rasterScale = scale;
        Renderer render;
        const auto init = render.init(renderer, spec, theme);
        CHECK(init.has_value());
        if (!init) continue;
        CHECK(render.atlasSize() == 256);
        CHECK(render.atlasSize() < 1024);

        // A dense 2x screen grows on demand rather than starting at 2048.
        if (scale > 1.5f) {
            constexpr int kWidth = 400;
            constexpr int kHeight = 200;
            SDL_Texture* target = makeTarget(renderer, kWidth, kHeight);
            CHECK(target != nullptr);
            if (target) {
                ScriptScreen screen(48, 8);
                uint32_t cp = 33;
                for (int y = 0; y < screen.rows(); ++y) {
                    for (int x = 0; x < screen.cols(); ++x) {
                        screen.set(x, y, cp);
                        if (++cp == 127) cp = 0x00A1;
                    }
                }
                SceneHolder holder;
                FrameScene scene =
                    sceneFor(screen, holder, render, kWidth, kHeight);
                (void)renderScene(renderer, render, target, scene, kWidth,
                                  kHeight);
                CHECK(render.atlasSize() > 256);
                CHECK(render.atlasSize() <= spec.maxAtlasSize);
                SDL_DestroyTexture(target);
            }
        }
        render.shutdown();
    }
}

void testFractionalSnappingWithGrowth(SDL_Renderer* renderer) {
    constexpr int kWidth = 320;
    constexpr int kHeight = 100;
    SDL_Texture* targetSmall = makeTarget(renderer, kWidth, kHeight);
    SDL_Texture* targetRef = makeTarget(renderer, kWidth, kHeight);
    CHECK(targetSmall != nullptr && targetRef != nullptr);
    if (!targetSmall || !targetRef) {
        if (targetSmall) SDL_DestroyTexture(targetSmall);
        if (targetRef) SDL_DestroyTexture(targetRef);
        return;
    }
    FontSpec smallSpec;
    smallSpec.rasterScale = 1.25f;
    smallSpec.atlasSize = 64;
    smallSpec.maxAtlasSize = 512;
    FontSpec refSpec = smallSpec;
    refSpec.atlasSize = 1024;
    refSpec.maxAtlasSize = 1024;
    const Theme theme = makeDefaultTheme();
    Renderer small;
    Renderer reference;
    const auto smallInit = small.init(renderer, smallSpec, theme);
    const auto refInit = reference.init(renderer, refSpec, theme);
    CHECK(smallInit.has_value());
    CHECK(refInit.has_value());
    if (!smallInit || !refInit) {
        SDL_DestroyTexture(targetSmall);
        SDL_DestroyTexture(targetRef);
        return;
    }

    ScriptScreen screen(36, 4);
    uint32_t cp = 33;
    for (int y = 0; y < screen.rows(); ++y) {
        for (int x = 0; x < screen.cols(); ++x) {
            screen.set(x, y, cp);
            if (++cp == 127) cp = 0x00A1;
        }
    }
    SceneHolder holderSmall;
    SceneHolder holderRef;
    FrameScene sceneSmall =
        sceneFor(screen, holderSmall, small, kWidth, kHeight);
    FrameScene sceneRef =
        sceneFor(screen, holderRef, reference, kWidth, kHeight);
    sceneSmall.pixelScaleX = 1.25f;
    sceneSmall.pixelScaleY = 1.25f;
    sceneRef.pixelScaleX = 1.25f;
    sceneRef.pixelScaleY = 1.25f;
    const auto pixelsSmall =
        renderScene(renderer, small, targetSmall, sceneSmall, kWidth, kHeight);
    const auto pixelsRef =
        renderScene(renderer, reference, targetRef, sceneRef, kWidth, kHeight);
    CHECK(samePixels(pixelsSmall, pixelsRef, "snapped growth frame"));
    CHECK(small.atlasSize() > 64);

    small.shutdown();
    reference.shutdown();
    SDL_DestroyTexture(targetSmall);
    SDL_DestroyTexture(targetRef);
}

void testCachesBoundedAndRebind(SDL_Renderer* renderer) {
    SDL_Texture* texture = SDL_CreateTexture(
        renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 256, 256);
    SDL_Texture* tiny = SDL_CreateTexture(
        renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 4, 4);
    CHECK(texture != nullptr && tiny != nullptr);
    if (!texture || !tiny) {
        if (texture) SDL_DestroyTexture(texture);
        if (tiny) SDL_DestroyTexture(tiny);
        return;
    }

    TextPainter text;
    CHECK(text.init(texture, 256, FontSpec{}));
    QuadBatch batch;
    batch.begin(renderer, texture, 256, text.white());
    const SDL_FColor color{1.0f, 1.0f, 1.0f, 1.0f};
    const int cw = text.cellWidth();
    const int ch = text.cellHeight();
    CHECK(cw > 0 && ch > 0);

    // Missing codepoints still populate the negative cache, so this drives
    // the glyph cache well past its cap without filling the atlas.
    const size_t over = TextPainter::kMaxGlyphCacheEntries + 128;
    for (size_t i = 0; i < over; ++i) {
        text.addGlyph(batch, 0.0f, 0.0f,
                      static_cast<uint32_t>(0x100000u + i), 0, cw, color);
    }
    CHECK(text.glyphCacheSize() <= TextPainter::kMaxGlyphCacheEntries);
    CHECK(text.glyphCacheSize() > 0);
    CHECK(!text.atlasOverflowed());

    // Unique clusters also stay bounded; the cache drops all entries when it
    // reaches the cap rather than growing without limit.
    const size_t clusterOver = TextPainter::kMaxClusterCacheEntries + 128;
    for (size_t i = 0; i < clusterOver; ++i) {
        std::array<uint32_t, 2> cps{
            static_cast<uint32_t>(0x100000u + i), 0x0301u};
        text.addCluster(batch, 0.0f, 0.0f, cps, 0, cw, color);
    }
    CHECK(text.clusterCacheSize() <= TextPainter::kMaxClusterCacheEntries);
    CHECK(text.glyphCacheSize() <= TextPainter::kMaxGlyphCacheEntries);

    // A tiny texture forces overflow cleanly; rebinding to a larger texture
    // clears both caches and the overflow flag, and redraws glyphs correctly.
    TextPainter tinyText;
    CHECK(tinyText.init(tiny, 4, FontSpec{}));
    QuadBatch tinyBatch;
    tinyBatch.begin(renderer, tiny, 4, tinyText.white());
    tinyText.addGlyph(tinyBatch, 0.0f, 0.0f, 'A', 0, tinyText.cellWidth(),
                      color);
    CHECK(tinyText.atlasOverflowed());
    CHECK(tinyText.glyphCacheSize() == 0);

    CHECK(tinyText.rebindAtlas(texture, 256));
    CHECK(!tinyText.atlasOverflowed());
    CHECK(tinyText.glyphCacheSize() == 0);
    CHECK(tinyText.clusterCacheSize() == 0);
    CHECK(tinyText.white().valid());
    tinyBatch.begin(renderer, texture, 256, tinyText.white());
    tinyText.beginFrame();
    tinyText.addGlyph(tinyBatch, 0.0f, 0.0f, 'A', 0, tinyText.cellWidth(),
                      color);
    CHECK(!tinyText.atlasOverflowed());
    CHECK(tinyText.glyphCacheSize() == 1);

    // Alpha and colour insertions into GlyphAtlas are covered in the packed
    // test above; make sure the white texel sampled by solid quads exists.
    CHECK(text.white().valid());
    CHECK(text.white().x >= 0 && text.white().y >= 0);

    text.shutdown();
    tinyText.shutdown();
    SDL_DestroyTexture(texture);
    SDL_DestroyTexture(tiny);
}

// The small text variant shares the atlas with the normal size but opens its
// own hinted faces at smallTextPx(): metrics shrink, cache keys stay distinct,
// and both variants can be drawn in one batch.
void testSmallTextVariant(SDL_Renderer* renderer) {
    SDL_Texture* texture = SDL_CreateTexture(
        renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 256, 256);
    CHECK(texture != nullptr);
    if (!texture) return;

    const FontSpec spec;
    TextPainter text;
    CHECK(text.init(texture, 256, spec));
    const int cw = text.cellWidth();
    const int ch = text.cellHeight();
    const int smallCw = text.cellWidth(TextSize::Small);
    const int smallCh = text.cellHeight(TextSize::Small);
    CHECK(smallTextPx(spec.px) < spec.px);
    CHECK(smallCw > 0 && smallCw <= cw);
    CHECK(smallCh > 0 && smallCh < ch);
    CHECK(text.ascent(TextSize::Small) > 0.0f);

    QuadBatch batch;
    batch.begin(renderer, texture, 256, text.white());
    const SDL_FColor color{1.0f, 1.0f, 1.0f, 1.0f};
    text.addGlyph(batch, 0.0f, 0.0f, 'A', 0, cw, color);
    const size_t normalEntries = text.glyphCacheSize();
    CHECK(normalEntries > 0);
    // The same codepoint at the small size is its own cache entry: the variant
    // bit keeps it from reusing the normal-size sprite.
    text.addGlyph(batch, 0.0f, 0.0f, 'A', 0, smallCw, color, TextSize::Small);
    CHECK(text.glyphCacheSize() == normalEntries + 1);
    CHECK(!text.atlasOverflowed());

    // The drawText/cluster paths reach the same variant, including the
    // ellipsis fallback and layered clusters.
    text.drawText(batch, "small output text", 0.0f, 0.0f,
                  static_cast<float>(smallCw * 10), color, TextSize::Small);
    const std::array<uint32_t, 2> cluster{'e', 0x0301u};
    text.addCluster(batch, 0.0f, 0.0f, cluster, 0, smallCw * 2, color,
                    TextSize::Small);
    CHECK(!text.atlasOverflowed());
    batch.flush();
    CHECK(std::string_view(SDL_GetError()).empty());

    // Changing the base font drops the cached small faces; the next query
    // derives the variant from the new size again.
    FontSpec bigger = spec;
    bigger.px = 24;
    CHECK(text.setFont(texture, 256, bigger));
    CHECK(text.cellWidth(TextSize::Small) < text.cellWidth());
    CHECK(text.cellHeight(TextSize::Small) < text.cellHeight());

    text.shutdown();
    SDL_DestroyTexture(texture);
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
        SDL_CreateWindow("popterm-atlas-tests", 320, 120, SDL_WINDOW_HIDDEN);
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

    testGlyphAtlasPackingAndReset(renderer);
    testRendererGrowsAndKeepsFrameCorrect(renderer);
    testRendererRepacksAtMaxSize(renderer);
    testColorEmojiAndCombiningClusters(renderer);
    testRendererStartsSmallAtAllDensities(renderer);
    testFractionalSnappingWithGrowth(renderer);
    testCachesBoundedAndRebind(renderer);
    testSmallTextVariant(renderer);

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    if (gFailures) {
        std::fprintf(stderr, "%d atlas check(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all atlas tests passed\n");
    return EXIT_SUCCESS;
}
