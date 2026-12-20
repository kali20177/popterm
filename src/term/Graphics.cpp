// Kitty graphics and sixel decoding. No SDL, no libvterm: the engine forwards
// raw fragments, this file owns the protocol state and the pixel buffers.
#include "term/Graphics.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <limits>
#include <cstring>
#include <unordered_set>
#include <utility>

#include "core/Log.h"
#include "core/Memory.h"

namespace pt {
namespace {

// Base64 used by kitty. Padding is optional (kitty omits it on chunk
// boundaries); data after padding and a lone trailing 6-bit group are errors.
int base64Value(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool parseUnsigned(std::string_view text, uint64_t* out) {
    if (text.empty()) return false;
    uint64_t value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + static_cast<uint64_t>(c - '0');
        if (value > 0xFFFFFFFFull) return false;
    }
    *out = value;
    return true;
}

bool parseSigned(std::string_view text, int64_t* out) {
    bool negative = false;
    if (!text.empty() && (text.front() == '-' || text.front() == '+')) {
        negative = text.front() == '-';
        text.remove_prefix(1);
    }
    if (text.empty()) return false;
    uint64_t magnitude = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        magnitude = magnitude * 10 + static_cast<uint64_t>(c - '0');
        if (magnitude > 0x7FFFFFFFull) return false;
    }
    *out = negative ? -static_cast<int64_t>(magnitude)
                    : static_cast<int64_t>(magnitude);
    return true;
}

// Parses a run of decimal parameters separated by ';'. Stops at the first byte
// that is neither a digit nor ';' (the next sixel command). Returns the number
// of parameters, or -1 when a value is absurdly long.
int parseParams(std::string_view text, size_t* pos, int* values, int maxCount) {
    int count = 0;
    int value = 0;
    bool have = false;
    while (*pos < text.size()) {
        const char c = text[*pos];
        if (c >= '0' && c <= '9') {
            if (value > 1000000) return -1;
            value = value * 10 + (c - '0');
            have = true;
            ++*pos;
        } else if (c == ';') {
            if (count < maxCount) values[count] = have ? value : 0;
            ++count;
            value = 0;
            have = false;
            ++*pos;
        } else {
            break;
        }
    }
    if (have) {
        if (count < maxCount) values[count] = value;
        ++count;
    }
    return count;
}

// Sixel RGB components are percentages (0-100). Some encoders emit 0-255
// directly; accept both rather than truncating a valid 100+ value to 255.
uint8_t sixelChannel(int value) {
    if (value <= 0) return 0;
    if (value <= 100) return static_cast<uint8_t>((value * 255 + 50) / 100);
    return static_cast<uint8_t>(std::min(value, 255));
}

// Streams base64 into a destination RGBA canvas of target dimensions,
// sampling source pixels on the fly. The decoded source size must match the
// header exactly; no full-size source buffer is materialised, so downscaling a
// large kitty image happens before decode/storage.
bool decodeKittyScaled(std::string_view in, int srcW, int srcH, int channels,
                       int dstW, int dstH, std::vector<uint8_t>* out) {
    if (srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0 || dstW > srcW ||
        dstH > srcH || (channels != 3 && channels != 4)) {
        return false;
    }
    const size_t expected = static_cast<size_t>(srcW) *
                            static_cast<size_t>(srcH) *
                            static_cast<size_t>(channels);
    out->assign(static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u, 0);

    std::vector<int> xMap(static_cast<size_t>(srcW), -1);
    std::vector<int> yMap(static_cast<size_t>(srcH), -1);
    for (int dx = 0; dx < dstW; ++dx) {
        int sx = static_cast<int>((static_cast<int64_t>(2 * dx + 1) * srcW) /
                                  (2 * dstW));
        sx = std::clamp(sx, 0, srcW - 1);
        if (xMap[static_cast<size_t>(sx)] < 0) {
            xMap[static_cast<size_t>(sx)] = dx;
        }
    }
    for (int dy = 0; dy < dstH; ++dy) {
        int sy = static_cast<int>((static_cast<int64_t>(2 * dy + 1) * srcH) /
                                  (2 * dstH));
        sy = std::clamp(sy, 0, srcH - 1);
        if (yMap[static_cast<size_t>(sy)] < 0) {
            yMap[static_cast<size_t>(sy)] = dy;
        }
    }

    std::array<uint8_t, 4> pixel{};
    int fill = 0;
    int sx = 0;
    int sy = 0;
    size_t decoded = 0;
    const auto emit = [&](uint8_t byte) -> bool {
        if (decoded >= expected) return false;
        ++decoded;
        pixel[static_cast<size_t>(fill++)] = byte;
        if (fill == channels) {
            fill = 0;
            const int dx = xMap[static_cast<size_t>(sx)];
            const int dy = yMap[static_cast<size_t>(sy)];
            if (dx >= 0 && dy >= 0) {
                uint8_t* dest =
                    &(*out)[(static_cast<size_t>(dy) * static_cast<size_t>(dstW) +
                             static_cast<size_t>(dx)) *
                            4u];
                dest[0] = pixel[0];
                dest[1] = pixel[1];
                dest[2] = pixel[2];
                dest[3] = channels == 4 ? pixel[3] : 255;
            }
            if (++sx == srcW) {
                sx = 0;
                ++sy;
            }
        }
        return true;
    };

    uint32_t acc = 0;
    int bits = 0;
    size_t chars = 0;
    size_t padding = 0;
    bool sawPad = false;
    for (const char raw : in) {
        const unsigned char c = static_cast<unsigned char>(raw);
        if (c == '=') {
            if (++padding > 2) return false;
            sawPad = true;
            continue;
        }
        if (sawPad) return false;
        const int value = base64Value(c);
        if (value < 0) return false;
        acc = ((acc << 6) | static_cast<uint32_t>(value)) & 0xFFFFFFu;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (!emit(static_cast<uint8_t>((acc >> bits) & 0xFFu))) return false;
        }
        ++chars;
    }
    if (chars % 4 == 1) return false;
    if (bits >= 6) return false;
    if (bits > 0 && (acc & ((1u << bits) - 1u)) != 0) return false;
    if (padding > 0 && (chars + padding) % 4 != 0) return false;
    return decoded == expected && sy == srcH;
}

// Scales (width, height) down to fit maxDimension on both edges without
// upscaling; the aspect ratio stays unchanged.
void fitWithinDimension(int width, int height, int maxDimension, int* outW,
                        int* outH) {
    int w = std::max(1, width);
    int h = std::max(1, height);
    const int maxDim = std::max(1, maxDimension);
    if (w > maxDim || h > maxDim) {
        const int side = std::max(w, h);
        const int scaledW = static_cast<int>(
            static_cast<int64_t>(w) * maxDim / side);
        const int scaledH = static_cast<int>(
            static_cast<int64_t>(h) * maxDim / side);
        w = std::clamp(scaledW, 1, maxDim);
        h = std::clamp(scaledH, 1, maxDim);
    }
    *outW = w;
    *outH = h;
}

struct SixelDecoded {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
};

enum class SixelStatus { Ok, Malformed, TooLarge };

int parseRepeatInt(std::string_view text, size_t* pos) {
    int value = 0;
    bool have = false;
    while (*pos < text.size() && text[*pos] >= '0' && text[*pos] <= '9') {
        if (value > 1000000) return -1;
        value = value * 10 + (text[*pos] - '0');
        have = true;
        ++*pos;
    }
    return have ? value : -1;
}

// First pass: compute a sixel payload's source raster extent without
// allocating pixel storage. The decoder then maps source pixels into the
// smaller target canvas directly, so a huge payload never materialises a
// full-size RGBA buffer.
SixelStatus measureSixel(std::string_view payload, int maxSourceDimension,
                         size_t maxSourceBytes, int* outW, int* outH) {
    const int maxDim = std::max(1, maxSourceDimension);
    int x = 0;
    int y = 0;
    int maxX = 0;
    int maxY = 0;
    int rasterW = 0;
    int rasterH = 0;
    const auto applyDraw = [&](int repeat, int value) -> bool {
        if (repeat <= 0 || x > maxDim - repeat) return false;
        int highestBit = -1;
        for (int bit = 0; bit < 6; ++bit) {
            if (value & (1 << bit)) highestBit = bit;
        }
        if (highestBit >= 0) {
            if (y > maxDim - (highestBit + 1)) return false;
            maxY = std::max(maxY, y + highestBit + 1);
        }
        maxX = std::max(maxX, x + repeat);
        x += repeat;
        return true;
    };

    size_t i = 0;
    while (i < payload.size()) {
        const char c = payload[i];
        if (c == '#') {
            ++i;
            int values[5] = {0, 0, 0, 0, 0};
            const int count = parseParams(payload, &i, values, 5);
            if (count <= 0) return SixelStatus::Malformed;
            const int index = values[0];
            if (index < 0 || index > 255) return SixelStatus::Malformed;
            if (count == 1) {
                // register selection
            } else if (count >= 5 &&
                       (values[1] == 2 || values[1] == 1)) {
                // colour definition (RGB or unsupported HLS placeholder)
            } else {
                return SixelStatus::Malformed;
            }
        } else if (c == '"') {
            ++i;
            int values[4] = {0, 0, 0, 0};
            const int count = parseParams(payload, &i, values, 4);
            if (count < 0) return SixelStatus::Malformed;
            if (count >= 3) rasterW = values[2];
            if (count >= 4) rasterH = values[3];
            if (rasterW < 0 || rasterH < 0 || rasterW > maxDim ||
                rasterH > maxDim) {
                return SixelStatus::TooLarge;
            }
        } else if (c == '!') {
            ++i;
            const int repeat = parseRepeatInt(payload, &i);
            if (repeat <= 0 || i >= payload.size()) {
                return SixelStatus::Malformed;
            }
            const char sixel = payload[i++];
            if (sixel < 0x3F || sixel > 0x7E) {
                return SixelStatus::Malformed;
            }
            if (repeat > maxDim || !applyDraw(repeat, sixel - 0x3F)) {
                return SixelStatus::TooLarge;
            }
        } else if (c == '$') {
            ++i;
            x = 0;
        } else if (c == '-') {
            ++i;
            x = 0;
            if (y < maxDim) y = std::min(maxDim, y + 6);
        } else if (c == '?') {
            ++i;
        } else if (c >= 0x3F && c <= 0x7E) {
            ++i;
            if (!applyDraw(1, c - 0x3F)) return SixelStatus::TooLarge;
        } else if (c == '\r' || c == '\n' || c == ' ' || c == '\t') {
            ++i;
        } else {
            return SixelStatus::Malformed;
        }
    }

    const int width = std::max(rasterW, maxX);
    const int height = std::max(rasterH, maxY);
    if (width <= 0 || height <= 0) return SixelStatus::Malformed;
    if (width > maxDim || height > maxDim) return SixelStatus::TooLarge;
    if (static_cast<size_t>(width) * static_cast<size_t>(height) * 4u >
        maxSourceBytes) {
        return SixelStatus::TooLarge;
    }
    *outW = width;
    *outH = height;
    return SixelStatus::Ok;
}

// Decodes one sixel payload directly into a target RGBA canvas, mapping each
// source pixel through nearest-neighbour scaling.
class SixelDecoder {
public:
    SixelDecoder(int maxSourceDimension, int sourceWidth, int sourceHeight,
                 int targetWidth, int targetHeight)
        : maxSourceDimension_(std::max(1, maxSourceDimension)),
          sourceWidth_(std::max(1, sourceWidth)),
          sourceHeight_(std::max(1, sourceHeight)),
          targetWidth_(std::max(1, targetWidth)),
          targetHeight_(std::max(1, targetHeight)),
          rgba_(static_cast<size_t>(targetWidth_) *
                    static_cast<size_t>(targetHeight_) * 4u,
                0) {
        palette_[0] = {0, 0, 0};
        palette_[1] = {255, 255, 255};
    }

    SixelStatus decode(std::string_view payload, bool transparent,
                       SixelDecoded* out) {
        bool transparentBackground = transparent;
        size_t i = 0;
        while (i < payload.size()) {
            const char c = payload[i];
            if (c == '#') {
                ++i;
                int values[5] = {0, 0, 0, 0, 0};
                const int count = parseParams(payload, &i, values, 5);
                if (count < 0) return SixelStatus::Malformed;
                if (count == 0) return SixelStatus::Malformed;
                const int index = values[0];
                if (index < 0 || index > 255) return SixelStatus::Malformed;
                if (count == 1) {
                    current_ = index;
                } else if (count >= 5 && values[1] == 2) {
                    palette_[static_cast<size_t>(index)] = {
                        sixelChannel(values[2]), sixelChannel(values[3]),
                        sixelChannel(values[4])};
                    current_ = index;
                } else if (count >= 5 && values[1] == 1) {
                    // HLS colour space is out of scope; keep the register.
                } else {
                    return SixelStatus::Malformed;
                }
            } else if (c == '"') {
                ++i;
                int values[4] = {0, 0, 0, 0};
                const int count = parseParams(payload, &i, values, 4);
                if (count < 0) return SixelStatus::Malformed;
            } else if (c == '!') {
                ++i;
                const int repeat = parseRepeatInt(payload, &i);
                if (repeat <= 0 || i >= payload.size()) {
                    return SixelStatus::Malformed;
                }
                const char sixel = payload[i++];
                if (sixel < 0x3F || sixel > 0x7E) {
                    return SixelStatus::Malformed;
                }
                if (repeat > maxSourceDimension_ ||
                    !drawSixel(sixel, repeat)) {
                    return SixelStatus::TooLarge;
                }
            } else if (c == '$') {
                ++i;
                x_ = 0;
            } else if (c == '-') {
                ++i;
                x_ = 0;
                if (y_ < maxSourceDimension_) {
                    y_ = std::min(maxSourceDimension_, y_ + 6);
                }
            } else if (c == '?') {
                ++i;
                transparentBackground = true;
            } else if (c >= 0x3F && c <= 0x7E) {
                ++i;
                if (!drawSixel(c, 1)) return SixelStatus::TooLarge;
            } else if (c == '\r' || c == '\n' || c == ' ' || c == '\t') {
                ++i;
            } else {
                return SixelStatus::Malformed;
            }
        }
        if (!transparentBackground) {
            const std::array<uint8_t, 3>& bg =
                palette_[static_cast<size_t>(0)];
            for (size_t p = 0; p + 3 < rgba_.size(); p += 4) {
                if (rgba_[p + 3] != 0) continue;
                rgba_[p] = bg[0];
                rgba_[p + 1] = bg[1];
                rgba_[p + 2] = bg[2];
                rgba_[p + 3] = 255;
            }
        }
        out->width = targetWidth_;
        out->height = targetHeight_;
        out->rgba = std::move(rgba_);
        return SixelStatus::Ok;
    }

private:
    bool drawSixel(char sixel, int repeat) {
        const int value = static_cast<unsigned char>(sixel) - 0x3F;
        int highestBit = -1;
        for (int bit = 0; bit < 6; ++bit) {
            if (value & (1 << bit)) highestBit = bit;
        }
        if (repeat <= 0 || repeat > maxSourceDimension_ ||
            x_ > maxSourceDimension_ - repeat) {
            return false;
        }
        if (highestBit >= 0) {
            if (y_ > maxSourceDimension_ - (highestBit + 1)) return false;
            const std::array<uint8_t, 3>& rgb =
                palette_[static_cast<size_t>(current_)];
            for (int dx = 0; dx < repeat; ++dx) {
                const int sx = x_ + dx;
                const int dstX = static_cast<int>(
                    static_cast<int64_t>(sx) * targetWidth_ / sourceWidth_);
                for (int bit = 0; bit <= highestBit; ++bit) {
                    if (!(value & (1 << bit))) continue;
                    const int sy = y_ + bit;
                    const int dstY = static_cast<int>(
                        static_cast<int64_t>(sy) * targetHeight_ /
                        sourceHeight_);
                    if (dstX < 0 || dstX >= targetWidth_ || dstY < 0 ||
                        dstY >= targetHeight_) {
                        continue;
                    }
                    uint8_t* pixel =
                        &rgba_[(static_cast<size_t>(dstY) *
                                    static_cast<size_t>(targetWidth_) +
                                static_cast<size_t>(dstX)) *
                               4u];
                    pixel[0] = rgb[0];
                    pixel[1] = rgb[1];
                    pixel[2] = rgb[2];
                    pixel[3] = 255;
                }
            }
        }
        x_ += repeat;
        return true;
    }

    int maxSourceDimension_ = 8192;
    int sourceWidth_ = 1;
    int sourceHeight_ = 1;
    int targetWidth_ = 1;
    int targetHeight_ = 1;
    std::array<std::array<uint8_t, 3>, 256> palette_{};
    int current_ = 0;
    int x_ = 0;
    int y_ = 0;
    std::vector<uint8_t> rgba_;
};

}  // namespace

GraphicsBudget::GraphicsBudget(const GraphicsBudgetLimits& limits)
    : limits_(limits) {
    if (limits_.maxTotalBytes < 1) limits_.maxTotalBytes = 1;
    if (limits_.maxImages < 1) limits_.maxImages = 1;
}

void GraphicsBudget::attach(GraphicsParser* parser) {
    if (std::find(parsers_.begin(), parsers_.end(), parser) ==
        parsers_.end()) {
        parsers_.push_back(parser);
    }
}

void GraphicsBudget::detach(GraphicsParser* parser) {
    parsers_.erase(std::remove(parsers_.begin(), parsers_.end(), parser),
                   parsers_.end());
}

void GraphicsBudget::add(size_t bytes, size_t images) {
    usedBytes_ += bytes;
    imageCount_ += images;
}

void GraphicsBudget::remove(size_t bytes, size_t images) {
    usedBytes_ = bytes >= usedBytes_ ? 0 : usedBytes_ - bytes;
    imageCount_ = images >= imageCount_ ? 0 : imageCount_ - images;
}

GraphicsBudget& sharedGraphicsBudget() {
    // Leaked on purpose: parsers may be destroyed during static teardown in
    // an arbitrary order relative to a function-local static object.
    static GraphicsBudget* budget = new GraphicsBudget();
    return *budget;
}

namespace {

std::atomic<uint64_t> nextImageUse{1};

uint64_t touchUseTicket() {
    return nextImageUse.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace

GraphicsParser::GraphicsParser(const GraphicsLimits& limits,
                               GraphicsBudget* budget)
    : limits_(limits), budget_(budget ? budget : &sharedGraphicsBudget()) {
    if (limits_.maxDimension < 1) limits_.maxDimension = 1;
    if (limits_.maxSourceDimension < limits_.maxDimension) {
        limits_.maxSourceDimension = limits_.maxDimension;
    }
    if (limits_.maxSourceBytes < 4) limits_.maxSourceBytes = 4;
    if (limits_.maxTotalBytes < 1) limits_.maxTotalBytes = 1;
    if (limits_.maxImages < 1) limits_.maxImages = 1;
    if (limits_.maxPlacements < 1) limits_.maxPlacements = 1;
}

GraphicsParser::~GraphicsParser() {
    if (budget_ && !images_.empty()) {
        budget_->remove(imageBytes_, images_.size());
        budget_->detach(this);
    }
}

void GraphicsParser::setCellSize(int width, int height) {
    cellWidth_ = std::max(1, width);
    cellHeight_ = std::max(1, height);
}

void GraphicsParser::setCursor(int col, int row) {
    cursorCol_ = std::max(0, col);
    cursorRow_ = std::max(0, row);
}

void GraphicsParser::feedApc(std::string_view payload, bool initial,
                             bool final) {
    if (initial) {
        // A new APC opens here. libvterm delivers no final fragment for a
        // string aborted by CAN/SUB or a stray ESC, so anything still
        // buffered belongs to the abandoned string and must not be prepended
        // to this one. (A chunked kitty transmission deliberately spans
        // several complete APCs; kittyPending_ carries that state instead of
        // apcBuffer_, so it is not reset here.)
        apcBuffer_.clear();
        releaseCapacity(apcBuffer_);
        apcDiscard_ = false;
    }
    if (apcDiscard_) {
        if (final) apcDiscard_ = false;
        return;
    }
    const size_t limit = limits_.maxSourceBytes / 3u * 4u + 64u;
    if (payload.size() > limit || apcBuffer_.size() > limit - payload.size()) {
        apcBuffer_.clear();
        releaseCapacity(apcBuffer_);
        apcDiscard_ = !final;
        warnOnce(&warnedTooLarge_,
                 "graphics: kitty APC exceeds the payload cap; ignored");
        return;
    }
    if (!payload.empty()) apcBuffer_.append(payload.data(), payload.size());
    if (!final) return;

    std::string sequence;
    sequence.swap(apcBuffer_);
    handleKittyApc(sequence);
}

void GraphicsParser::feedDcs(std::string_view command,
                             const GraphicStringFragment& data) {
    if (data.initial) {
        dcsBuffer_.clear();
        releaseCapacity(dcsBuffer_);
        dcsCommand_.clear();
        releaseCapacity(dcsCommand_);
        if (!command.empty()) {
            dcsCommand_.assign(command.data(), command.size());
        }
        dcsOverflow_ = false;
    }
    if (dcsOverflow_) {
        if (data.final) dcsOverflow_ = false;
        return;
    }
    const std::string_view bytes = data.view();
    const size_t limit = limits_.maxSourceBytes + 64u;
    if (bytes.size() > limit || dcsBuffer_.size() > limit - bytes.size()) {
        dcsBuffer_.clear();
        releaseCapacity(dcsBuffer_);
        dcsOverflow_ = !data.final;
        warnOnce(&warnedTooLarge_,
                 "graphics: DCS payload exceeds the payload cap; ignored");
        return;
    }
    if (!bytes.empty()) dcsBuffer_.append(bytes.data(), bytes.size());
    if (!data.final) return;

    handleSixel(dcsCommand_, dcsBuffer_);
    dcsBuffer_.clear();
    releaseCapacity(dcsBuffer_);
    dcsCommand_.clear();
    releaseCapacity(dcsCommand_);
}

void GraphicsParser::clearPlacements() {
    const bool changed = !placements_.empty() || !images_.empty() ||
                         kittyPending_ || !apcBuffer_.empty() ||
                         !dcsBuffer_.empty();
    placements_.clear();
    // With the placements gone nothing references the decoded images, so
    // clear screen/alt-switch/resize releases their memory too.
    if (!images_.empty()) {
        if (budget_) {
            budget_->remove(imageBytes_, images_.size());
            budget_->detach(this);
        }
        images_.clear();
        imageUse_.clear();
        imageBytes_ = 0;
    }
    kittyPending_ = false;
    kittyPayload_.clear();
    releaseCapacity(kittyPayload_);
    apcBuffer_.clear();
    releaseCapacity(apcBuffer_);
    apcDiscard_ = false;
    dcsBuffer_.clear();
    releaseCapacity(dcsBuffer_);
    dcsCommand_.clear();
    releaseCapacity(dcsCommand_);
    dcsOverflow_ = false;
    if (changed) bump();
}

void GraphicsParser::releaseUnreferencedImages() {
    if (images_.empty()) return;
    std::unordered_set<uint32_t> referenced;
    referenced.reserve(placements_.size());
    for (const GraphicPlacement& placement : placements_) {
        if (placement.valid) referenced.insert(placement.imageId);
    }
    std::vector<uint32_t> victims;
    for (const auto& [id, image] : images_) {
        (void)image;
        if (!referenced.contains(id)) victims.push_back(id);
    }
    if (victims.empty()) return;
    for (const uint32_t id : victims) eraseImage(id);
    releaseBudgetIfEmpty();
    bump();
}

void GraphicsParser::clearImages() {
    const bool changed = !images_.empty() || !placements_.empty();
    placements_.clear();
    releaseCapacity(placements_);
    if (budget_ && !images_.empty()) {
        budget_->remove(imageBytes_, images_.size());
        budget_->detach(this);
    }
    images_.clear();
    releaseCapacity(images_);
    imageUse_.clear();
    imageBytes_ = 0;
    kittyPending_ = false;
    kittyPayload_.clear();
    releaseCapacity(kittyPayload_);
    apcBuffer_.clear();
    releaseCapacity(apcBuffer_);
    apcDiscard_ = false;
    dcsBuffer_.clear();
    releaseCapacity(dcsBuffer_);
    dcsCommand_.clear();
    releaseCapacity(dcsCommand_);
    dcsOverflow_ = false;
    if (changed) bump();
}

void GraphicsParser::reset() {
    clearImages();
    nextAutoId_ = 1;
    nextSerial_ = 1;
    cursorCol_ = 0;
    cursorRow_ = 0;
}

void GraphicsParser::releaseIdleMemory() {
    if (apcBuffer_.empty()) releaseCapacity(apcBuffer_);
    if (dcsBuffer_.empty()) releaseCapacity(dcsBuffer_);
    if (dcsCommand_.empty()) releaseCapacity(dcsCommand_);
    if (kittyPayload_.empty()) releaseCapacity(kittyPayload_);
    if (images_.empty()) {
        releaseCapacity(images_);
        releaseCapacity(imageUse_);
    } else {
        images_.rehash(images_.size());
        imageUse_.rehash(imageUse_.size());
    }
    shrinkCapacity(placements_);
}

const GraphicImage* GraphicsParser::image(uint32_t id) const {
    const auto it = images_.find(id);
    if (it == images_.end()) return nullptr;
    imageUse_[id] = touchUseTicket();
    return &it->second;
}

bool GraphicsParser::parseKittyControl(std::string_view control,
                                       KittyControl* out) {
    KittyControl parsed;
    size_t pos = 0;
    while (pos < control.size()) {
        size_t comma = control.find(',', pos);
        if (comma == std::string_view::npos) comma = control.size();
        const std::string_view entry = control.substr(pos, comma - pos);
        pos = comma + 1;
        if (entry.empty()) continue;
        if (entry.size() < 2 || entry[1] != '=') return false;

        const char key = entry[0];
        const std::string_view value = entry.substr(2);
        uint64_t number = 0;
        int64_t signedNumber = 0;
        switch (key) {
            case 'a':
                if (value.empty()) return false;
                parsed.action = value[0];
                break;
            case 'f':
                if (!parseUnsigned(value, &number)) return false;
                parsed.format = static_cast<int>(number);
                break;
            case 't':
                if (value.empty()) return false;
                parsed.medium = value[0];
                break;
            case 's':
                if (!parseUnsigned(value, &number)) return false;
                parsed.width = static_cast<int>(number);
                break;
            case 'v':
                if (!parseUnsigned(value, &number)) return false;
                parsed.height = static_cast<int>(number);
                break;
            case 'i':
                if (!parseUnsigned(value, &number)) return false;
                parsed.imageId = static_cast<uint32_t>(number);
                break;
            case 'p':
                if (!parseUnsigned(value, &number)) return false;
                parsed.placementId = static_cast<uint32_t>(number);
                break;
            case 'c':
                if (!parseUnsigned(value, &number)) return false;
                parsed.cols = static_cast<int>(number);
                break;
            case 'r':
                if (!parseUnsigned(value, &number)) return false;
                parsed.rows = static_cast<int>(number);
                break;
            case 'z':
                if (!parseSigned(value, &signedNumber)) return false;
                parsed.z = static_cast<int>(signedNumber);
                break;
            case 'C':
                if (!parseUnsigned(value, &number)) return false;
                parsed.noCursorMove = number != 0;
                break;
            case 'm':
                if (!parseUnsigned(value, &number) || number > 1) return false;
                parsed.more = static_cast<int>(number);
                break;
            case 'd':
                parsed.deleteWhat = value.empty() ? '\0' : value[0];
                break;
            case 'q':
                parsed.quiet = true;
                break;
            case 'o':
                if (value == "z") parsed.compressed = true;
                break;
            case 'x':
            case 'y':
            case 'w':
            case 'h':
            case 'X':
            case 'Y':
                // Pixel offsets / source rectangles are not applied; the
                // placement still lands on the cursor cell.
                if (!parseUnsigned(value, &number)) return false;
                break;
            default:
                warnOnce(&warnedUnknownKey_,
                         "graphics: unsupported kitty key ignored");
                break;
        }
    }
    *out = parsed;
    return true;
}

void GraphicsParser::handleKittyApc(std::string_view sequence) {
    // Every kitty APC starts with 'G'. Other APC users are ignored.
    if (sequence.empty() || sequence.front() != 'G') return;
    const std::string_view body = sequence.substr(1);
    const size_t semi = body.find(';');
    const std::string_view control =
        semi == std::string_view::npos ? body : body.substr(0, semi);
    const std::string_view data =
        semi == std::string_view::npos ? std::string_view{}
                                       : body.substr(semi + 1);

    KittyControl parsed;
    if (!parseKittyControl(control, &parsed)) {
        kittyPending_ = false;
        kittyPayload_.clear();
        releaseCapacity(kittyPayload_);
        warnOnce(&warnedMalformed_, "graphics: malformed kitty control data");
        return;
    }

    if (kittyPending_) {
        const size_t limit = limits_.maxSourceBytes / 3u * 4u + 64u;
        if (data.size() > limit ||
            kittyPayload_.size() > limit - data.size()) {
            kittyPending_ = false;
            kittyPayload_.clear();
            releaseCapacity(kittyPayload_);
            warnOnce(&warnedTooLarge_,
                     "graphics: kitty transmission exceeds the payload cap");
            return;
        }
        if (!data.empty()) {
            kittyPayload_.append(data.data(), data.size());
        }
        if (parsed.more == 1) return;

        const KittyControl controlData = kittyControl_;
        std::string payload;
        payload.swap(kittyPayload_);
        kittyPending_ = false;
        finishKittyTransmission(controlData, payload);
        return;
    }

    if (parsed.more == 1) {
        kittyPending_ = true;
        kittyControl_ = parsed;
        kittyPayload_.clear();
        releaseCapacity(kittyPayload_);
        if (!data.empty()) {
            kittyPayload_.assign(data.data(), data.size());
        }
        return;
    }
    finishKittyTransmission(parsed, data);
}

void GraphicsParser::finishKittyTransmission(const KittyControl& control,
                                             std::string_view base64) {
    if (control.action == 'q') {
        // Query: treated as "unsupported", so no reply is generated.
        return;
    }
    if (control.action == 'd') {
        deleteFromKitty(control);
        return;
    }
    if (control.action != 't' && control.action != 'T') {
        warnOnce(&warnedAction_,
                 "graphics: unsupported kitty action ignored");
        return;
    }
    if (control.medium != 'd') {
        warnOnce(&warnedFile_,
                 "graphics: kitty file/shared-memory transmission is not "
                 "supported; ignored");
        return;
    }
    if (control.compressed) {
        warnOnce(&warnedCompression_,
                 "graphics: kitty zlib-compressed payloads are not supported; "
                 "ignored");
        return;
    }
    if (control.format == 100) {
        warnOnce(&warnedPng_,
                 "graphics: kitty PNG payloads are not supported (none are "
                 "linked); ignored");
        return;
    }
    if (control.format != 24 && control.format != 32) {
        warnOnce(&warnedFormat_,
                 "graphics: unsupported kitty pixel format ignored");
        return;
    }
    if (control.width <= 0 || control.height <= 0) {
        warnOnce(&warnedMalformed_,
                 "graphics: kitty image without valid dimensions; ignored");
        return;
    }
    if (control.width > limits_.maxSourceDimension ||
        control.height > limits_.maxSourceDimension) {
        warnOnce(&warnedTooLarge_,
                 "graphics: kitty source image exceeds the dimension cap; "
                 "ignored");
        return;
    }

    const size_t pixels = static_cast<size_t>(control.width) *
                          static_cast<size_t>(control.height);
    const size_t channels = control.format == 24 ? 3u : 4u;
    const size_t sourceBytes = pixels * channels;
    if (sourceBytes > limits_.maxSourceBytes) {
        warnOnce(&warnedTooLarge_,
                 "graphics: kitty source image exceeds the memory cap; "
                 "ignored");
        return;
    }

    // The target display size comes from explicit c/r cells or, when absent,
    // from the source pixel size. Clamp that to maxDimension before decoding
    // so an oversized payload is never expanded at full source resolution.
    int displayCols = control.cols > 0
                          ? control.cols
                          : ceilDiv(control.width, cellWidth_);
    int displayRows = control.rows > 0
                          ? control.rows
                          : ceilDiv(control.height, cellHeight_);
    displayCols = std::clamp(displayCols, 1, 4096);
    displayRows = std::clamp(displayRows, 1, 4096);
    const int64_t displayW = std::min<int64_t>(
        control.width, static_cast<int64_t>(displayCols) * cellWidth_);
    const int64_t displayH = std::min<int64_t>(
        control.height, static_cast<int64_t>(displayRows) * cellHeight_);
    int targetW = 0;
    int targetH = 0;
    fitWithinDimension(static_cast<int>(std::max<int64_t>(1, displayW)),
                       static_cast<int>(std::max<int64_t>(1, displayH)),
                       limits_.maxDimension, &targetW, &targetH);
    const size_t targetBytes = static_cast<size_t>(targetW) *
                               static_cast<size_t>(targetH) * 4u;
    if (targetBytes > limits_.maxTotalBytes ||
        targetBytes > budget_->limits().maxTotalBytes) {
        warnOnce(&warnedTooLarge_,
                 "graphics: kitty image exceeds the memory cap; ignored");
        return;
    }

    std::vector<uint8_t> rgba;
    if (!decodeKittyScaled(base64, control.width, control.height,
                           static_cast<int>(channels), targetW, targetH,
                           &rgba)) {
        warnOnce(&warnedMalformed_, "graphics: malformed kitty image data");
        return;
    }

    const uint32_t id =
        control.imageId != 0 ? control.imageId : allocateImageId();
    if (!storeImage(id, targetW, targetH, std::move(rgba))) {
        return;
    }
    if (control.action == 'T') {
        // Keep the display footprint derived from the source image even when
        // storage was downscaled to maxDimension.
        placeImage(id, displayCols, displayRows, control.z);
    }
}

void GraphicsParser::deleteFromKitty(const KittyControl& control) {
    switch (control.deleteWhat) {
        case 'a':
            clearImages();
            break;
        case 'A':
            clearPlacements();
            break;
        case 'i':
            if (control.imageId == 0) {
                warnOnce(&warnedMalformed_,
                         "graphics: kitty delete without an image id ignored");
            } else {
                deleteImage(control.imageId);
            }
            break;
        case 'p':
        case 'P':
            // Placement ids are not stored in v1: delete the image's
            // placements, which is the conservative reading of both forms.
            if (control.imageId == 0) {
                warnOnce(&warnedMalformed_,
                         "graphics: kitty placement delete without an image "
                         "id ignored");
            } else {
                removePlacementsFor(control.imageId);
                releaseUnreferencedImages();
            }
            break;
        case '\0':
            // Tolerate `a=d,i=N` and `a=d` as delete-by-id / delete-all.
            if (control.imageId != 0) {
                deleteImage(control.imageId);
            } else {
                clearImages();
            }
            break;
        default:
            warnOnce(&warnedAction_,
                     "graphics: unsupported kitty delete mode ignored");
            break;
    }
}

void GraphicsParser::handleSixel(std::string_view command,
                                 std::string_view payload) {
    if (command.empty() || command.back() != 'q') return;
    // An empty DCS string (`ESC P q ESC \`, possibly with whitespace) is a
    // support probe, not malformed image data: nothing to draw, no warning.
    if (payload.find_first_not_of(" \t\r\n") == std::string_view::npos) return;

    // DCS P2 = 1 selects a transparent background. Parameters are
    // P1;P2;P3, all optional.
    bool transparent = false;
    const std::string_view params = command.substr(0, command.size() - 1);
    size_t pos = 0;
    int parameter = 0;
    while (pos < params.size() && parameter < 3) {
        bool have = false;
        int value = 0;
        while (pos < params.size() && params[pos] >= '0' &&
               params[pos] <= '9') {
            if (value > 1000) break;
            value = value * 10 + (params[pos] - '0');
            have = true;
            ++pos;
        }
        if (parameter == 1 && have && value == 1) transparent = true;
        ++parameter;
        if (pos < params.size() && params[pos] == ';') {
            ++pos;
        } else {
            break;
        }
    }

    int sourceW = 0;
    int sourceH = 0;
    switch (measureSixel(payload, limits_.maxSourceDimension,
                         limits_.maxSourceBytes, &sourceW, &sourceH)) {
        case SixelStatus::Ok:
            break;
        case SixelStatus::TooLarge:
            warnOnce(&warnedTooLarge_,
                     "graphics: sixel source image exceeds the size cap; "
                     "ignored");
            return;
        case SixelStatus::Malformed:
            warnOnce(&warnedMalformed_, "graphics: malformed sixel payload");
            return;
    }

    int targetW = 0;
    int targetH = 0;
    fitWithinDimension(sourceW, sourceH, limits_.maxDimension, &targetW,
                       &targetH);
    const size_t targetBytes = static_cast<size_t>(targetW) *
                               static_cast<size_t>(targetH) * 4u;
    if (targetBytes > limits_.maxTotalBytes ||
        targetBytes > budget_->limits().maxTotalBytes) {
        warnOnce(&warnedTooLarge_,
                 "graphics: sixel image exceeds the memory cap; ignored");
        return;
    }

    SixelDecoder decoder(limits_.maxSourceDimension, sourceW, sourceH, targetW,
                         targetH);
    SixelDecoded decoded;
    switch (decoder.decode(payload, transparent, &decoded)) {
        case SixelStatus::Ok:
            break;
        case SixelStatus::TooLarge:
            warnOnce(&warnedTooLarge_,
                     "graphics: sixel image exceeds the size cap; ignored");
            return;
        case SixelStatus::Malformed:
            warnOnce(&warnedMalformed_, "graphics: malformed sixel payload");
            return;
    }

    const uint32_t id = allocateImageId();
    if (!storeImage(id, decoded.width, decoded.height,
                    std::move(decoded.rgba))) {
        return;
    }
    placeImage(id, ceilDiv(sourceW, cellWidth_), ceilDiv(sourceH, cellHeight_),
               0);
}

void GraphicsParser::placeImage(uint32_t id, int cols, int rows, int z) {
    const GraphicImage* img = image(id);
    if (!img) return;
    if (cols <= 0) cols = ceilDiv(img->width, cellWidth_);
    if (rows <= 0) rows = ceilDiv(img->height, cellHeight_);
    cols = std::clamp(cols, 1, 4096);
    rows = std::clamp(rows, 1, 4096);

    GraphicPlacement placement;
    placement.imageId = id;
    placement.x = std::max(0, cursorCol_);
    placement.y = std::max(0, cursorRow_);
    placement.cols = cols;
    placement.rows = rows;
    placement.z = std::clamp(z, -4096, 4096);
    placement.valid = true;
    placements_.push_back(placement);
    if (placements_.size() > limits_.maxPlacements) {
        placements_.erase(placements_.begin());
    }
    bump();
}

bool GraphicsParser::storeImage(uint32_t id, int width, int height,
                                std::vector<uint8_t> rgba) {
    if (width <= 0 || height <= 0 || width > limits_.maxDimension ||
        height > limits_.maxDimension) {
        warnOnce(&warnedTooLarge_,
                 "graphics: image exceeds the dimension cap; ignored");
        return false;
    }
    const size_t bytes = rgba.size();
    if (bytes == 0 || bytes > limits_.maxTotalBytes ||
        bytes > budget_->limits().maxTotalBytes) {
        warnOnce(&warnedTooLarge_,
                 "graphics: image exceeds the memory cap; ignored");
        return false;
    }

    const auto existing = images_.find(id);
    const bool replacing = existing != images_.end();
    const size_t previous = replacing ? existing->second.rgba.size() : 0;

    // Per-pane LRU eviction: discard the least recently used images (and
    // their placements) until the new image fits. Replacing an id subtracts
    // its old bytes first and never evicts the id being replaced.
    for (;;) {
        const bool countFits =
            replacing || images_.size() + 1 <= limits_.maxImages;
        const bool bytesFit =
            imageBytes_ - previous + bytes <= limits_.maxTotalBytes;
        if (countFits && bytesFit) break;
        uint32_t victim = 0;
        if (!oldestImage(id, &victim)) {
            warnOnce(&warnedTooLarge_,
                     "graphics: image exceeds the memory cap; ignored");
            return false;
        }
        eraseImage(victim);
    }

    // Shared across-pane LRU eviction applies the same rule against the
    // process-wide budget.
    for (;;) {
        const size_t budgetPrevious =
            replacing ? std::min(budget_->usedBytes(), previous) : 0;
        const size_t budgetImagesPrev =
            replacing ? std::min(budget_->imageCount(), size_t{1}) : 0;
        const bool bytesFit =
            budget_->usedBytes() - budgetPrevious + bytes <=
            budget_->limits().maxTotalBytes;
        const bool countFits =
            budget_->imageCount() - budgetImagesPrev + 1 <=
            budget_->limits().maxImages;
        if (bytesFit && countFits) break;

        GraphicsParser* victimParser = nullptr;
        uint32_t victimId = 0;
        uint64_t oldest = std::numeric_limits<uint64_t>::max();
        for (GraphicsParser* parser : budget_->parsers_) {
            for (const auto& [candidateId, candidate] : parser->images_) {
                (void)candidate;
                if (parser == this && candidateId == id) continue;
                const auto useIt = parser->imageUse_.find(candidateId);
                const uint64_t use =
                    useIt == parser->imageUse_.end() ? 0 : useIt->second;
                if (victimParser == nullptr || use < oldest) {
                    victimParser = parser;
                    victimId = candidateId;
                    oldest = use;
                }
            }
        }
        if (victimParser == nullptr) {
            warnOnce(&warnedTooLarge_,
                     "graphics: shared image cache exceeds the memory cap; "
                     "ignored");
            return false;
        }
        victimParser->eraseImage(victimId);
        // The victim may have been this parser's last image; re-check the
        // local budget too when it belonged to us.
        if (victimParser == this) {
            while (imageBytes_ - previous + bytes > limits_.maxTotalBytes ||
                   (!replacing &&
                    images_.size() + 1 > limits_.maxImages)) {
                uint32_t nextVictim = 0;
                if (!oldestImage(id, &nextVictim)) break;
                eraseImage(nextVictim);
            }
        }
    }

    GraphicImage stored;
    stored.id = id;
    stored.width = width;
    stored.height = height;
    stored.rgba = std::move(rgba);
    stored.serial = nextSerial_++;
    if (!replacing) budget_->attach(this);
    images_[id] = std::move(stored);
    imageUse_[id] = touchUseTicket();
    imageBytes_ = imageBytes_ - previous + bytes;
    if (replacing) {
        budget_->remove(previous, 1);
    }
    budget_->add(bytes, 1);
    bump();
    return true;
}

void GraphicsParser::removePlacementsFor(uint32_t id) {
    const auto first = std::remove_if(
        placements_.begin(), placements_.end(),
        [id](const GraphicPlacement& placement) {
            return placement.imageId == id;
        });
    if (first == placements_.end()) return;
    placements_.erase(first, placements_.end());
    bump();
}

void GraphicsParser::eraseImage(uint32_t id) {
    const auto it = images_.find(id);
    if (it == images_.end()) return;
    const size_t bytes = it->second.rgba.size();
    imageBytes_ -= bytes;
    images_.erase(it);
    imageUse_.erase(id);
    if (budget_) budget_->remove(bytes, 1);
    removePlacementsFor(id);
    releaseBudgetIfEmpty();
}

void GraphicsParser::deleteImage(uint32_t id) {
    if (images_.find(id) == images_.end()) return;
    eraseImage(id);
    bump();
}

void GraphicsParser::releaseBudgetIfEmpty() {
    if (images_.empty() && budget_) budget_->detach(this);
}

bool GraphicsParser::oldestImage(uint32_t excludeId, uint32_t* out) const {
    bool found = false;
    uint64_t oldest = std::numeric_limits<uint64_t>::max();
    uint32_t victim = 0;
    for (const auto& [id, image] : images_) {
        (void)image;
        if (id == excludeId) continue;
        const auto useIt = imageUse_.find(id);
        const uint64_t use = useIt == imageUse_.end() ? 0 : useIt->second;
        if (!found || use < oldest || (use == oldest && id < victim)) {
            found = true;
            oldest = use;
            victim = id;
        }
    }
    if (!found) return false;
    *out = victim;
    return true;
}

uint32_t GraphicsParser::allocateImageId() {
    while (nextAutoId_ == 0 || images_.find(nextAutoId_) != images_.end()) {
        ++nextAutoId_;
        if (nextAutoId_ == 0) nextAutoId_ = 1;
    }
    return nextAutoId_++;
}

int GraphicsParser::ceilDiv(int value, int divisor) const {
    const int d = std::max(1, divisor);
    if (value <= 0) return 1;
    return (value + d - 1) / d;
}

void GraphicsParser::warnOnce(bool* flag, const char* message) {
    if (*flag) return;
    *flag = true;
    logWarn("{}", message);
}

}  // namespace pt
