// Draws kitty/sixel images into the terminal grid.
//
// The painter owns one SDL_Texture per (image id, image serial) and draws each
// placement scaled to its cell rectangle. It is deliberately the only place
// that knows graphics about SDL textures; the terminal core stays SDL-free.
//
// Layering: Renderer flushes the grid quads, calls paint(), then continues with
// the search, scrollbar, tab strip and menu quads, so images sit above the
// grid and below every UI overlay. The tab strip is above the grid and never
// overlaps a placement.
#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>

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

    // Reconciles the texture cache against the scene's ScreenView and draws
    // every placement in z order. Textures for deleted or replaced images are
    // destroyed here, so an empty placement list still releases memory.
    void paint(SDL_Renderer* renderer, const FrameScene& scene,
               const GridGeometry& grid);

private:
    struct CachedTexture {
        SDL_Texture* texture = nullptr;
        uint64_t serial = 0;
        size_t bytes = 0;
        uint64_t lastFrame = 0;
    };

    void destroy(CachedTexture& entry);
    void evictExcept(uint32_t protectedId);
    SDL_Texture* textureFor(SDL_Renderer* renderer, const GraphicImage& image,
                            size_t* bytes);

    std::unordered_map<uint32_t, CachedTexture> textures_;
    const ScreenView* screen_ = nullptr;
    // ScreenView::graphicsEpoch() of screen_. Together with the pointer this
    // detects a new engine allocated at a closed tab's address, where image
    // ids and serials restart and would otherwise alias cached textures.
    uint64_t epoch_ = 0;
    size_t textureBytes_ = 0;
    uint64_t frame_ = 0;
    bool createWarned_ = false;
    bool invalidWarned_ = false;
};

}  // namespace pt
