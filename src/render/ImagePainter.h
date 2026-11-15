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

#include <SDL3/SDL.h>

#include "core/GridGeometry.h"
#include "render/Painter.h"

namespace pt {

class ImagePainter {
public:
    ImagePainter() = default;
    ~ImagePainter();

    ImagePainter(const ImagePainter&) = delete;
    ImagePainter& operator=(const ImagePainter&) = delete;

    // Releases every cached texture. Must run while the SDL_Renderer is alive.
    void shutdown();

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
    void evictExcept(const TextureKey& protectedKey);
    SDL_Texture* textureFor(SDL_Renderer* renderer, const GraphicImage& image,
                            size_t* bytes);

    std::map<TextureKey, CachedTexture> textures_;
    size_t textureBytes_ = 0;
    uint64_t frame_ = 0;
    bool createWarned_ = false;
    bool invalidWarned_ = false;
};

}  // namespace pt
