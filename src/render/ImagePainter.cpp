#include "render/ImagePainter.h"

#include <algorithm>
#include <limits>
#include <vector>

#include "core/Log.h"
#include "core/Types.h"

namespace pt {

ImagePainter::ImagePainter(const ImageTextureCacheLimits& limits)
    : limits_(limits) {}

ImagePainter::~ImagePainter() { shutdown(); }

void ImagePainter::shutdown() {
    for (auto& [key, entry] : textures_) {
        (void)key;
        destroy(entry);
    }
    textures_.clear();
    textureBytes_ = 0;
    frame_ = 0;
    createWarned_ = false;
    invalidWarned_ = false;
}

ImageTextureCacheStats ImagePainter::stats() const {
    return ImageTextureCacheStats{textures_.size(), textureBytes_};
}

void ImagePainter::removeEntry(const TextureKey& key) {
    const auto it = textures_.find(key);
    if (it == textures_.end()) return;
    textureBytes_ -= it->second.bytes;
    destroy(it->second);
    textures_.erase(it);
}

void ImagePainter::beginFrame(std::span<const PaneScene> panes) {
    for (auto it = textures_.begin(); it != textures_.end();) {
        const ScreenView* screen = it->first.screen;
        const bool visible =
            std::any_of(panes.begin(), panes.end(),
                        [screen](const PaneScene& pane) {
                            return pane.screen == screen;
                        });
        if (visible) {
            ++it;
            continue;
        }
        textureBytes_ -= it->second.bytes;
        destroy(it->second);
        it = textures_.erase(it);
    }
}

void ImagePainter::releaseScreen(const ScreenView* screen) {
    if (!screen) return;
    for (auto it = textures_.begin(); it != textures_.end();) {
        if (it->first.screen != screen) {
            ++it;
            continue;
        }
        textureBytes_ -= it->second.bytes;
        destroy(it->second);
        it = textures_.erase(it);
    }
}

bool ImagePainter::fitsLimits(size_t bytes) const {
    return limits_.maxTexturesPerPane > 0 && limits_.maxTotalTextures > 0 &&
           bytes <= limits_.maxBytesPerPane &&
           bytes <= limits_.maxTotalBytes;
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
            logWarn("graphics: SDL_CreateTexture failed: {}", SDL_GetError());
        }
        return nullptr;
    }
    if (!SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND) ||
        !SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR) ||
        !SDL_UpdateTexture(texture, nullptr, image.rgba.data(),
                           image.width * 4)) {
        if (!createWarned_) {
            createWarned_ = true;
            logWarn("graphics: SDL image texture setup failed: {}",
                    SDL_GetError());
        }
        SDL_DestroyTexture(texture);
        return nullptr;
    }
    *bytes = static_cast<size_t>(needed);
    return texture;
}

void ImagePainter::evictScreen(const TextureKey& protectedKey) {
    for (;;) {
        size_t screenBytes = 0;
        size_t screenTextures = 0;
        for (const auto& [key, entry] : textures_) {
            if (key.screen != protectedKey.screen) continue;
            screenBytes += entry.bytes;
            ++screenTextures;
        }
        if (screenBytes <= limits_.maxBytesPerPane &&
            screenTextures <= limits_.maxTexturesPerPane) {
            return;
        }
        auto victim = textures_.end();
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        for (auto it = textures_.begin(); it != textures_.end(); ++it) {
            if (it->first.screen != protectedKey.screen) continue;
            if (it->first.screen == protectedKey.screen &&
                it->first.imageId == protectedKey.imageId) {
                continue;
            }
            if (it->second.lastFrame <= oldest) {
                oldest = it->second.lastFrame;
                victim = it;
            }
        }
        if (victim == textures_.end()) return;  // only the live texture left
        removeEntry(victim->first);
    }
}

void ImagePainter::evictGlobal(const TextureKey& protectedKey) {
    while (textureBytes_ > limits_.maxTotalBytes ||
           textures_.size() > limits_.maxTotalTextures) {
        auto victim = textures_.end();
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        for (auto it = textures_.begin(); it != textures_.end(); ++it) {
            if (it->first.screen == protectedKey.screen &&
                it->first.imageId == protectedKey.imageId) {
                continue;
            }
            if (it->second.lastFrame <= oldest) {
                oldest = it->second.lastFrame;
                victim = it;
            }
        }
        if (victim == textures_.end()) return;  // only the live texture left
        removeEntry(victim->first);
    }
}

void ImagePainter::paint(SDL_Renderer* renderer, const PaneScene& pane,
                         const GridGeometry& grid) {
    ++frame_;
    if (!renderer || !pane.screen) return;
    const uint64_t epoch = pane.screen->graphicsEpoch();

    // Reconcile this pane's entries only: other panes' textures stay cached
    // for their own paint call. A new engine at a closed pane's address has a
    // new epoch, so its restarted ids and serials cannot alias old pixels.
    for (auto it = textures_.begin(); it != textures_.end();) {
        if (it->first.screen != pane.screen) {
            ++it;
            continue;
        }
        const GraphicImage* image = pane.screen->graphic(it->first.imageId);
        if (!image || image->serial != it->second.serial ||
            epoch != it->second.epoch) {
            textureBytes_ -= it->second.bytes;
            destroy(it->second);
            it = textures_.erase(it);
        } else {
            ++it;
        }
    }

    if (pane.graphics.empty()) return;

    // Paint lower z first; stable for equal z so placement order matches the
    // order the program transmitted them.
    std::vector<const GraphicPlacement*> ordered;
    ordered.reserve(pane.graphics.size());
    for (const GraphicPlacement& placement : pane.graphics) {
        if (!placement.valid || placement.cols <= 0 || placement.rows <= 0) {
            continue;
        }
        if (placement.x >= grid.cols || placement.y >= grid.rows) continue;
        ordered.push_back(&placement);
    }
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const GraphicPlacement* a,
                        const GraphicPlacement* b) { return a->z < b->z; });

    const int gridLeft = grid.gridLeft();
    const int gridTop = grid.gridTop();
    const int gridRight = gridLeft + grid.cols * grid.cellW;
    const int gridBottom = gridTop + grid.rows * grid.cellH;

    for (const GraphicPlacement* placement : ordered) {
        const GraphicImage* image = pane.screen->graphic(placement->imageId);
        if (!image || image->width <= 0 || image->height <= 0) continue;

        const TextureKey key{pane.screen, image->id};
        auto cached = textures_.find(key);
        if (cached == textures_.end() ||
            cached->second.serial != image->serial ||
            cached->second.epoch != epoch) {
            if (!fitsLimits(static_cast<size_t>(image->width) *
                            static_cast<size_t>(image->height) * 4u)) {
                removeEntry(key);
                continue;
            }
            size_t bytes = 0;
            SDL_Texture* texture = textureFor(renderer, *image, &bytes);
            if (!texture) continue;
            const auto existing = textures_.find(key);
            if (existing != textures_.end()) {
                textureBytes_ -= existing->second.bytes;
                destroy(existing->second);
            }
            CachedTexture entry;
            entry.texture = texture;
            entry.serial = image->serial;
            entry.epoch = epoch;
            entry.bytes = bytes;
            textureBytes_ += bytes;
            textures_[key] = entry;
        }
        CachedTexture& entry = textures_[key];
        entry.lastFrame = frame_;
        evictScreen(key);
        evictGlobal(key);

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
