// Shared vertex batching for every painter.
#include "render/Painter.h"

#include <cmath>

#include "core/Memory.h"

namespace pt {
namespace {

// SDL_RenderGeometry indices are 32-bit; 8192 quads keeps one flush well
// below driver command-buffer limits while covering a large visible grid.
constexpr int kMaxQuads = 8192;

}  // namespace

SDL_FColor toFColor(uint32_t rgb) {
    return SDL_FColor{static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f,
                      static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f,
                      static_cast<float>(rgb & 0xFFu) / 255.0f, 1.0f};
}

SDL_FColor halfBlend(const SDL_FColor& fg, const SDL_FColor& bg) {
    return SDL_FColor{(fg.r + bg.r) * 0.5f, (fg.g + bg.g) * 0.5f,
                      (fg.b + bg.b) * 0.5f, fg.a};
}

SDL_FColor mixColor(const SDL_FColor& a, const SDL_FColor& b, float t) {
    return SDL_FColor{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
                      a.b + (b.b - a.b) * t, 1.0f};
}

void QuadBatch::begin(SDL_Renderer* renderer, SDL_Texture* atlasTexture,
                      int atlasSize, const AtlasRect& white) {
    renderer_ = renderer;
    atlasTexture_ = atlasTexture;
    atlasSize_ = atlasSize;
    white_ = white;
    vertices_.clear();
    indices_.clear();
    if (vertices_.capacity() < static_cast<size_t>(kMaxQuads) * 4) {
        vertices_.reserve(static_cast<size_t>(kMaxQuads) * 4);
        indices_.reserve(static_cast<size_t>(kMaxQuads) * 6);
    }
}

void QuadBatch::beginRecording(std::vector<QuadGeometry>& chunks) {
    recording_ = &chunks;
    recordingNext_ = 0;
}

void QuadBatch::finishRecording() {
    if (recording_) recording_->resize(recordingNext_);
    recording_ = nullptr;
    recordingNext_ = 0;
}

void QuadBatch::setWhite(const AtlasRect& white, int atlasSize) {
    white_ = white;
    atlasSize_ = atlasSize;
}

float QuadBatch::whiteU() const {
    return (static_cast<float>(white_.x) + 0.5f) /
           static_cast<float>(atlasSize_);
}

float QuadBatch::whiteV() const {
    return (static_cast<float>(white_.y) + 0.5f) /
           static_cast<float>(atlasSize_);
}

void QuadBatch::addQuad(float x0, float y0, float x1, float y1,
                        const SDL_FColor& color, float u0, float v0, float u1,
                        float v1) {
    const int base = static_cast<int>(vertices_.size());
    vertices_.push_back(SDL_Vertex{{x0, y0}, color, {u0, v0}});
    vertices_.push_back(SDL_Vertex{{x1, y0}, color, {u1, v0}});
    vertices_.push_back(SDL_Vertex{{x1, y1}, color, {u1, v1}});
    vertices_.push_back(SDL_Vertex{{x0, y1}, color, {u0, v1}});
    indices_.push_back(base);
    indices_.push_back(base + 1);
    indices_.push_back(base + 2);
    indices_.push_back(base);
    indices_.push_back(base + 2);
    indices_.push_back(base + 3);
    flushIfFull();
}

void QuadBatch::addSolidQuad(float x0, float y0, float x1, float y1,
                             const SDL_FColor& color) {
    const float u = whiteU();
    const float v = whiteV();
    addQuad(x0, y0, x1, y1, color, u, v, u, v);
}

void QuadBatch::addPanel(float x0, float y0, float x1, float y1,
                         const SDL_FColor& panel, const SDL_FColor& border) {
    addSolidQuad(x0 + 3.0f, y0 + 3.0f, x1 + 3.0f, y1 + 3.0f,
                 SDL_FColor{0.0f, 0.0f, 0.0f, 0.35f});
    addSolidQuad(x0, y0, x1, y1, panel);
    addSolidQuad(x0, y0, x1, y0 + 1.0f, border);
    addSolidQuad(x0, y1 - 1.0f, x1, y1, border);
    addSolidQuad(x0, y0, x0 + 1.0f, y1, border);
    addSolidQuad(x1 - 1.0f, y0, x1, y1, border);
}

void QuadBatch::addPoly4(const float xs[4], const float ys[4],
                         const SDL_FColor& c) {
    const float u = whiteU();
    const float v = whiteV();
    const int base = static_cast<int>(vertices_.size());
    for (int i = 0; i < 4; ++i) {
        vertices_.push_back(SDL_Vertex{{xs[i], ys[i]}, c, {u, v}});
    }
    indices_.push_back(base);
    indices_.push_back(base + 1);
    indices_.push_back(base + 2);
    indices_.push_back(base);
    indices_.push_back(base + 2);
    indices_.push_back(base + 3);
    flushIfFull();
}

void QuadBatch::addDisc(float cx, float cy, float radius, int segments,
                        const SDL_FColor& color) {
    if (radius <= 0.0f || segments < 3) return;
    const float u = whiteU();
    const float v = whiteV();
    const int base = static_cast<int>(vertices_.size());
    vertices_.push_back(SDL_Vertex{{cx, cy}, color, {u, v}});
    for (int i = 0; i <= segments; ++i) {
        const float a = 6.2831853f * static_cast<float>(i) /
                        static_cast<float>(segments);
        vertices_.push_back(SDL_Vertex{
            {cx + std::cos(a) * radius, cy + std::sin(a) * radius}, color,
            {u, v}});
    }
    for (int i = 0; i < segments; ++i) {
        indices_.push_back(base);
        indices_.push_back(base + 1 + i);
        indices_.push_back(base + 2 + i);
    }
    flushIfFull();
}

void QuadBatch::flushIfFull() {
    if (static_cast<int>(vertices_.size()) >= kMaxQuads * 4) flush();
}

void QuadBatch::flush() {
    if (vertices_.empty()) return;
    SDL_RenderGeometry(renderer_, atlasTexture_, vertices_.data(),
                       static_cast<int>(vertices_.size()), indices_.data(),
                       static_cast<int>(indices_.size()));
    if (recording_) {
        if (recordingNext_ >= recording_->size()) recording_->emplace_back();
        QuadGeometry& chunk = (*recording_)[recordingNext_++];
        chunk.vertices.swap(vertices_);
        chunk.indices.swap(indices_);
        // The batch now owns the chunk's previous buffers; clear only, so
        // the next chunk of this build reuses that capacity too.
        vertices_.clear();
        indices_.clear();
    } else {
        vertices_.clear();
        indices_.clear();
    }
}

void QuadBatch::clear() {
    recording_ = nullptr;
    recordingNext_ = 0;
    vertices_.clear();
    indices_.clear();
    renderer_ = nullptr;
    atlasTexture_ = nullptr;
    atlasSize_ = 0;
    white_ = AtlasRect{};
}

void QuadBatch::releaseCapacity() {
    pt::releaseCapacity(vertices_);
    pt::releaseCapacity(indices_);
}

}  // namespace pt
