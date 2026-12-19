// Shelf-packed glyph atlas.
//
// SDL3 has no 8-bit alpha-only texture format, so the atlas is RGBA8888:
// glyph coverage is expanded to white RGB + alpha. Text colour comes from the
// per-vertex colour, so one atlas entry is reusable for every colour.
#pragma once

#include <cstdint>
#include <memory>

struct SDL_Texture;

namespace pt {

struct AtlasRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    bool valid() const { return w > 0 && h > 0; }
};

class GlyphAtlas {
public:
    GlyphAtlas();
    ~GlyphAtlas();

    GlyphAtlas(const GlyphAtlas&) = delete;
    GlyphAtlas& operator=(const GlyphAtlas&) = delete;

    bool init(SDL_Texture* texture, int size);
    void reset();
    void shutdown();

    // Copies an A8 coverage bitmap into the atlas (expanded to RGBA) and
    // uploads only that rect. Returns false when the atlas is full; the
    // caller discards its frame, grows or resets the texture, and redraws.
    bool insert(int w, int h, const uint8_t* pixels, int pitch, AtlasRect* out);

    // Copies a straight-alpha RGBA8888 image (colour glyphs / emoji).
    bool insertRGBA(int w, int h, const uint8_t* rgba, int pitch,
                    AtlasRect* out);

    bool full() const;
    int size() const;
    SDL_Texture* texture() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
