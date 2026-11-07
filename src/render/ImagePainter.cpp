#include "render/ImagePainter.h"

#include <algorithm>
#include <limits>
#include <vector>

#include "core/Log.h"
#include "core/Types.h"

namespace pt {
namespace {

// Texture memory is separate from the engine's decoded-image budget: a large
// scrollback of images should not pin an equally large set of GPU copies.
constexpr size_t kMaxTextureBytes = 32u * 1024u * 1024u;
constexpr size_t kMaxTextures = 64;

}  // namespace

ImagePainter::~ImagePainter() { shutdown(); }

void ImagePainter::shutdown() {
    for (auto& [id, entry] : textures_) {
        (void)id;
        destroy(entry);
    }
    textures_.clear();
    screen_ = nullptr;
    epoch_ = 0;
    textureBytes_ = 0;
    frame_ = 0;
    createWarned_ = false;
    invalidWarned_ = false;
}

void ImagePainter::destroy(CachedTexture& entry) {
    if (entry.texture) {
        SDL_DestroyTexture(entry.texture);
        entry.texture = nullptr;
    }
    entry.bytes = 0;
}

SDL_Texture* ImagePainter::textureFor(SDL_Renderer* renderer,
                                      const GraphicImage& image,
                                      size_t* bytes) {
    // The decoder promises width*height*4 bytes with a width*4 pitch.
    // SDL_UpdateTexture copies height*pitch bytes from image.rgba, so a short
    // buffer (a decoder bug or a hand-built image) would read out of bounds.
    // Validate before any SDL call instead of trusting the size.
    const bool pitchFits =
        image.width > 0 && image.width <= std::numeric_limits<int>::max() / 4;
    const uint64_t needed = pitchFits
                                ? static_cast<uint64_t>(image.width) *
                                      static_cast<uint64_t>(image.height) * 4u
                                : 0;
    if (!pitchFits || image.height <= 0 ||
        needed > static_cast<uint64_t>(image.rgba.size())) {
        if (!invalidWarned_) {
            invalidWarned_ = true;
            logWarn("graphics: decoded image buffer does not match its "
                    "dimensions; skipped");
        }
        return nullptr;
    }
    SDL_Texture* texture =
        SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                          SDL_TEXTUREACCESS_STATIC, image.width, image.height);
    if (!texture) {
        if (!createWarned_) {
            createWarned_ = true;
            logWarn("graphics: SDL_CreateTexture failed: %s", SDL_GetError());
        }
        return nullptr;
    }
    if (!SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND) ||
        !SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR) ||
        !SDL_UpdateTexture(texture, nullptr, image.rgba.data(),
                           image.width * 4)) {
        if (!createWarned_) {
            createWarned_ = true;
            logWarn("graphics: SDL image texture setup failed: %s",
                    SDL_GetError());
        }
        SDL_DestroyTexture(texture);
        return nullptr;
    }
    *bytes = static_cast<size_t>(needed);
    return texture;
}

void ImagePainter::evictExcept(uint32_t protectedId) {
    while (!textures_.empty() &&
           (textureBytes_ > kMaxTextureBytes ||
            textures_.size() > kMaxTextures)) {
        auto victim = textures_.end();
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        for (auto it = textures_.begin(); it != textures_.end(); ++it) {
            if (it->first == protectedId) continue;
            if (it->second.lastFrame <= oldest) {
                oldest = it->second.lastFrame;
                victim = it;
            }
        }
        if (victim == textures_.end()) break;  // only the live texture left
        textureBytes_ -= victim->second.bytes;
        destroy(victim->second);
        textures_.erase(victim);
    }
}

void ImagePainter::paint(SDL_Renderer* renderer, const FrameScene& scene,
                         const GridGeometry& grid) {
    ++frame_;
    if (!renderer || !scene.screen) return;
    const uint64_t epoch = scene.screen->graphicsEpoch();
    if (scene.screen != screen_ || epoch != epoch_) {
        // Texture ids are per terminal; a tab switch must not reuse another
        // tab's pixels for a colliding id. The epoch also catches a new engine
        // allocated at the closed tab's address, whose ids and serials restart
        // from the same values.
        shutdown();
        screen_ = scene.screen;
        epoch_ = epoch;
        ++frame_;
    }

    // Drop textures whose image was deleted or re-transmitted (a new serial
    // means the pixels changed even though the id stayed the same).
    for (auto it = textures_.begin(); it != textures_.end();) {
        const GraphicImage* image = scene.screen->graphic(it->first);
        if (!image || image->serial != it->second.serial) {
            textureBytes_ -= it->second.bytes;
            destroy(it->second);
            it = textures_.erase(it);
        } else {
            ++it;
        }
    }

    if (scene.graphics.empty()) return;

    // Paint lower z first; stable for equal z so placement order matches the
    // order the program transmitted them.
    std::vector<const GraphicPlacement*> ordered;
    ordered.reserve(scene.graphics.size());
    for (const GraphicPlacement& placement : scene.graphics) {
        if (!placement.valid || placement.cols <= 0 || placement.rows <= 0) {
            continue;
        }
        if (placement.x >= grid.cols || placement.y >= grid.rows) continue;
        ordered.push_back(&placement);
    }
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const GraphicPlacement* a,
                        const GraphicPlacement* b) { return a->z < b->z; });

    const int gridLeft = grid.padding;
    const int gridTop = grid.gridTop();
    const int gridRight = grid.padding + grid.cols * grid.cellW;
    const int gridBottom = gridTop + grid.rows * grid.cellH;

    for (const GraphicPlacement* placement : ordered) {
        const GraphicImage* image = scene.screen->graphic(placement->imageId);
        if (!image || image->width <= 0 || image->height <= 0) continue;

        auto cached = textures_.find(image->id);
        if (cached == textures_.end() ||
            cached->second.serial != image->serial) {
            size_t bytes = 0;
            SDL_Texture* texture = textureFor(renderer, *image, &bytes);
            if (!texture) continue;
            const auto existing = textures_.find(image->id);
            if (existing != textures_.end()) {
                textureBytes_ -= existing->second.bytes;
                destroy(existing->second);
            }
            CachedTexture entry;
            entry.texture = texture;
            entry.serial = image->serial;
            entry.bytes = bytes;
            textureBytes_ += bytes;
            textures_[image->id] = entry;
        }
        CachedTexture& entry = textures_[image->id];
        entry.lastFrame = frame_;
        evictExcept(image->id);

        const Rect cell =
            grid.cellRect(std::max(0, placement->x), std::max(0, placement->y));
        const int fullW = placement->cols * grid.cellW;
        const int fullH = placement->rows * grid.cellH;
        const int left = std::max(cell.x, gridLeft);
        const int top = std::max(cell.y, gridTop);
        const int right = std::min(cell.x + fullW, gridRight);
        const int bottom = std::min(cell.y + fullH, gridBottom);
        if (right <= left || bottom <= top || fullW <= 0 || fullH <= 0) {
            continue;
        }

        // Clip by trimming the source rect, so a partly visible image keeps
        // its aspect instead of being squashed into the visible cells.
        SDL_FRect src;
        src.x = static_cast<float>(left - cell.x) /
                static_cast<float>(fullW) * static_cast<float>(image->width);
        src.y = static_cast<float>(top - cell.y) /
                static_cast<float>(fullH) * static_cast<float>(image->height);
        src.w = static_cast<float>(right - left) /
                static_cast<float>(fullW) * static_cast<float>(image->width);
        src.h = static_cast<float>(bottom - top) /
                static_cast<float>(fullH) * static_cast<float>(image->height);
        SDL_FRect dst;
        dst.x = static_cast<float>(left);
        dst.y = static_cast<float>(top);
        dst.w = static_cast<float>(right - left);
        dst.h = static_cast<float>(bottom - top);
        SDL_RenderTexture(renderer, entry.texture, &src, &dst);
    }
}

}  // namespace pt
