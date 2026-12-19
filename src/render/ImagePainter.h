// Draws kitty/sixel images into one split pane's grid.
//
// The painter owns one SDL_Texture per (ScreenView, image id) and draws each
// placement scaled to its cell rectangle. It is deliberately the only place
// that knows graphics about SDL textures; the terminal core stays SDL-free.
//
// Layering: Renderer flushes the pane's grid quads, calls paint(), then
// continues with the chrome quads, so images sit above the grid and below
// every UI overlay. Each pane is clipped to its own grid rect by the Renderer.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>

#include <SDL3/SDL.h>

#include "core/GridGeometry.h"
#include "render/Painter.h"

namespace pt {

// Texture-cache budgets. Per-pane bounds cap one split pane; global bounds
// cap every pane together. Crossing any bound evicts the least recently drawn
// textures first; the image currently being drawn is protected. Both are
// lower than the old single global 32 MiB / 64 texture cache.
struct ImageTextureCacheLimits {
    size_t maxBytesPerPane = 12u * 1024u * 1024u;
    size_t maxTexturesPerPane = 8;
    size_t maxTotalBytes = 24u * 1024u * 1024u;
    size_t maxTotalTextures = 16;
};

struct ImageTextureCacheStats {
    size_t textures = 0;
    size_t bytes = 0;
};

class ImagePainter {
public:
    explicit ImagePainter(const ImageTextureCacheLimits& limits = {});
    ~ImagePainter();

    ImagePainter(const ImagePainter&) = delete;
    ImagePainter& operator=(const ImagePainter&) = delete;

    // Releases every cached texture. Must run while the SDL_Renderer is alive.
    void shutdown();

    // Drops textures whose screen is not among this frame's visible panes.
    // Renderer calls this before painting the frame so a closed pane/tab or a
    // hidden tab releases its GPU copies immediately.
    void beginFrame(std::span<const PaneScene> panes);

    // Drops every texture cached for one screen (closed pane/tab or a tab
    // switched away from).
    void releaseScreen(const ScreenView* screen);

    // Current cache occupancy, used by tests and diagnostics.
    ImageTextureCacheStats stats() const;

    // Reconciles this pane's texture entries against its ScreenView and draws
    // every placement in z order. Textures for deleted or replaced images are
    // destroyed here, so an empty placement list still releases memory.
    void paint(SDL_Renderer* renderer, const PaneScene& pane,
               const GridGeometry& grid);

private:
    // Textures are per screen: a split tab paints several engines in one
    // frame, and a closed tab must not hand its pixels to a new engine that
    // happens to reuse an image id. The epoch catches an engine allocated at
    // the same address (ids and serials restart there).
    struct TextureKey {
        const ScreenView* screen = nullptr;
        uint32_t imageId = 0;
        bool operator<(const TextureKey& other) const {
            if (screen != other.screen) return screen < other.screen;
            return imageId < other.imageId;
        }
    };

    struct CachedTexture {
        SDL_Texture* texture = nullptr;
        uint64_t serial = 0;
        uint64_t epoch = 0;
        size_t bytes = 0;
        uint64_t lastFrame = 0;
    };

    void destroy(CachedTexture& entry);
    void removeEntry(const TextureKey& key);
    void evictScreen(const TextureKey& protectedKey);
    void evictGlobal(const TextureKey& protectedKey);
    bool fitsLimits(size_t bytes) const;
    SDL_Texture* textureFor(SDL_Renderer* renderer, const GraphicImage& image,
                            size_t* bytes);

    ImageTextureCacheLimits limits_;
    std::map<TextureKey, CachedTexture> textures_;
    size_t textureBytes_ = 0;
    uint64_t frame_ = 0;
    bool createWarned_ = false;
    bool invalidWarned_ = false;
};

}  // namespace pt
