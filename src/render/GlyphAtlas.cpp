// Shelf-packed RGBA8888 glyph atlas. SDL3 has no alpha-only texture format, so
// coverage is expanded to white RGB + alpha and tinted per vertex at draw time.
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstddef>
#include <vector>

#include "render/GlyphAtlas.h"

namespace pt {

struct GlyphAtlas::Impl {
    struct Shelf {
        int y = 0;
        int h = 0;
        int nextX = 0;
    };

    SDL_Texture* texture = nullptr;
    int size = 0;
    int usedY = 0;
    std::vector<Shelf> shelves;
    // Reused by insert() to expand A8 coverage to RGBA without a fresh
    // allocation per glyph.
    std::vector<uint8_t> scratch;

    void reset() {
        shelves.clear();
        usedY = 0;
        scratch.clear();
    }

    // Shelf-packs a w x h rect. Returns false when the atlas is full.
    bool place(int w, int h, int* outX, int* outY) {
        for (Shelf& shelf : shelves) {
            if (shelf.h >= h && shelf.nextX + w <= size) {
                *outX = shelf.nextX;
                *outY = shelf.y;
                shelf.nextX = *outX + w + 1;  // 1px padding between glyphs
                return true;
            }
        }
        if (usedY + h > size) return false;
        *outX = 0;
        *outY = usedY;
        shelves.push_back(Shelf{usedY, h, w + 1});
        usedY = *outY + h + 1;  // 1px padding between shelves
        return true;
    }

    bool upload(const uint8_t* rgba, int w, int h, int x, int y) {
        const SDL_Rect rect{x, y, w, h};
        return SDL_UpdateTexture(texture, &rect, rgba, w * 4);
    }
};

GlyphAtlas::GlyphAtlas() : impl_(std::make_unique<Impl>()) {}

GlyphAtlas::~GlyphAtlas() = default;

bool GlyphAtlas::init(SDL_Texture* texture, int size) {
    if (!impl_) impl_ = std::make_unique<Impl>();
    if (!texture || size <= 0) return false;
    impl_->texture = texture;
    impl_->size = size;
    impl_->reset();
    return true;
}

void GlyphAtlas::reset() {
    if (impl_) impl_->reset();
}

void GlyphAtlas::shutdown() {
    if (!impl_) return;
    impl_->texture = nullptr;
    impl_->size = 0;
    impl_->reset();
}

bool GlyphAtlas::insert(int w, int h, const uint8_t* pixels, int pitch,
                        AtlasRect* out) {
    if (out) *out = AtlasRect{};
    if (!impl_ || !impl_->texture) return false;
    if (!out || w <= 0 || h <= 0 || !pixels || pitch < w) return false;
    if (w > impl_->size || h > impl_->size) return false;

    int x = 0;
    int y = 0;
    if (!impl_->place(w, h, &x, &y)) return false;

    const size_t bytes =
        static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    impl_->scratch.assign(bytes, 255);
    uint8_t* rgba = impl_->scratch.data();
    for (int row = 0; row < h; ++row) {
        const uint8_t* src =
            pixels + static_cast<size_t>(row) * static_cast<size_t>(pitch);
        uint8_t* dst =
            rgba + static_cast<size_t>(row) * static_cast<size_t>(w) * 4u;
        for (int col = 0; col < w; ++col) dst[col * 4 + 3] = src[col];
    }

    if (!impl_->upload(rgba, w, h, x, y)) return false;

    out->x = x;
    out->y = y;
    out->w = w;
    out->h = h;
    return true;
}

bool GlyphAtlas::insertRGBA(int w, int h, const uint8_t* rgba, int pitch,
                            AtlasRect* out) {
    if (out) *out = AtlasRect{};
    if (!impl_ || !impl_->texture) return false;
    if (!out || w <= 0 || h <= 0 || !rgba || pitch < w * 4) return false;
    if (w > impl_->size || h > impl_->size) return false;

    int x = 0;
    int y = 0;
    if (!impl_->place(w, h, &x, &y)) return false;
    if (!impl_->upload(rgba, w, h, x, y)) return false;

    out->x = x;
    out->y = y;
    out->w = w;
    out->h = h;
    return true;
}

bool GlyphAtlas::full() const {
    if (!impl_ || !impl_->texture) return true;
    // A fresh 1x1 insert is the cheapest probe of remaining space.
    for (const Impl::Shelf& shelf : impl_->shelves) {
        if (shelf.h >= 1 && shelf.nextX + 1 <= impl_->size) return false;
    }
    return impl_->usedY + 1 > impl_->size;
}

int GlyphAtlas::size() const { return impl_ ? impl_->size : 0; }

SDL_Texture* GlyphAtlas::texture() const {
    return impl_ ? impl_->texture : nullptr;
}

}  // namespace pt
