// Kitty graphics and sixel decoding. No SDL, no libvterm: the engine forwards
// raw fragments, this file owns the protocol state and the pixel buffers.
#include "term/Graphics.h"

#include <algorithm>
#include <array>
#include <cstring>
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

// `maxOut` is the exact decoded size the caller expects (taken from the image
// header). The decoder stops at the first byte beyond it instead of expanding
// the whole payload first: a hostile APC can claim a 1x1 image and still carry
// megabytes of base64, and the full expansion would cost ~3x the payload cap
// in temporary memory. The caller's size check still rejects short output.
bool base64Decode(std::string_view in, size_t maxOut,
                  std::vector<uint8_t>* out) {
    out->clear();
    const size_t estimate = in.size() / 4 * 3 + 3;
    out->reserve(std::min(estimate, maxOut));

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
        if (sawPad) return false;  // data after padding
        const int value = base64Value(c);
        if (value < 0) return false;
        acc = ((acc << 6) | static_cast<uint32_t>(value)) & 0xFFFFFFu;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (out->size() >= maxOut) return false;
            out->push_back(static_cast<uint8_t>((acc >> bits) & 0xFFu));
        }
        ++chars;
    }
    // A base64 group has 4 characters; one leftover character carries only
    // 6 bits and can never encode a byte.
    if (chars % 4 == 1) return false;
    if (bits >= 6) return false;
    if (bits > 0 && (acc & ((1u << bits) - 1u)) != 0) return false;
    if (padding > 0 && (chars + padding) % 4 != 0) return false;
    return true;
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

struct SixelDecoded {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
};

enum class SixelStatus { Ok, Malformed, TooLarge };

// Decodes one sixel payload into an RGBA canvas. The parser wraps this so the
// decoder itself does not need to know about ids or placements.
class SixelDecoder {
public:
    SixelDecoder(int maxDimension, size_t maxBytes)
        : maxDimension_(std::max(1, maxDimension)), maxBytes_(maxBytes) {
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
                    // A colour definition also selects the register.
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
                if (count >= 3) rasterWidth_ = values[2];
                if (count >= 4) rasterHeight_ = values[3];
                if (rasterWidth_ < 0 || rasterHeight_ < 0 ||
                    rasterWidth_ > maxDimension_ ||
                    rasterHeight_ > maxDimension_) {
                    return SixelStatus::TooLarge;
                }
                if (static_cast<size_t>(rasterWidth_) *
                        static_cast<size_t>(rasterHeight_) * 4u >
                    maxBytes_) {
                    return SixelStatus::TooLarge;
                }
            } else if (c == '!') {
                ++i;
                const int repeat = parseInteger(payload, &i);
                if (repeat <= 0 || i >= payload.size()) {
                    return SixelStatus::Malformed;
                }
                const char sixel = payload[i++];
                if (sixel < 0x3F || sixel > 0x7E) {
                    return SixelStatus::Malformed;
                }
                if (repeat > maxDimension_) return SixelStatus::TooLarge;
                if (!drawSixel(sixel, repeat)) return SixelStatus::TooLarge;
            } else if (c == '$') {
                ++i;
                x_ = 0;
            } else if (c == '-') {
                ++i;
                x_ = 0;
                y_ += 6;
            } else if (c == '?') {
                // DEC transparent-background marker. '?' is also sixel value
                // 0, which draws nothing, so treating it as the marker is
                // harmless for real image data.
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
        return finish(transparentBackground, out);
    }

private:
    static int parseInteger(std::string_view text, size_t* pos) {
        int value = 0;
        bool have = false;
        while (*pos < text.size() && text[*pos] >= '0' &&
               text[*pos] <= '9') {
            if (value > 1000000) return -1;
            value = value * 10 + (text[*pos] - '0');
            have = true;
            ++*pos;
        }
        return have ? value : -1;
    }

    // Grow the sparse canvas so (x, y) is addressable. Rows hold RGBA with
    // alpha 0 for untouched pixels; the background is composed in finish().
    bool ensure(int x, int y) {
        if (x < 0 || y < 0 || x >= maxDimension_ || y >= maxDimension_) {
            return false;
        }
        if (static_cast<size_t>(y) >= rows_.size()) {
            if (rowCapacity_ > 0) {
                const size_t bytes = static_cast<size_t>(y + 1) *
                                     static_cast<size_t>(rowCapacity_) * 4u;
                if (bytes > maxBytes_) return false;
            }
            rows_.resize(static_cast<size_t>(y) + 1);
            if (rowCapacity_ > 0) {
                for (std::vector<uint8_t>& row : rows_) {
                    if (row.empty()) {
                        row.assign(static_cast<size_t>(rowCapacity_) * 4u, 0);
                    }
                }
            }
        }
        if (x >= rowCapacity_) {
            int capacity = rowCapacity_ == 0 ? 64 : rowCapacity_;
            while (capacity <= x && capacity < maxDimension_) {
                capacity *= 2;
            }
            capacity = std::min(capacity, maxDimension_);
            // A sparse canvas still stores every row at the same width. Shrink
            // the block to what the remaining byte budget can hold instead of
            // rejecting a small image that only touches a few columns.
            if (!rows_.empty()) {
                const size_t maxPixels =
                    maxBytes_ / (rows_.size() * 4u);
                if (maxPixels < static_cast<size_t>(capacity)) {
                    capacity = static_cast<int>(maxPixels);
                }
            }
            if (capacity <= x) return false;
            const size_t bytes = rows_.size() * static_cast<size_t>(capacity) *
                                 4u;
            if (bytes > maxBytes_) return false;
            for (std::vector<uint8_t>& row : rows_) {
                row.resize(static_cast<size_t>(capacity) * 4u, 0);
            }
            rowCapacity_ = capacity;
        }
        std::vector<uint8_t>& row = rows_[static_cast<size_t>(y)];
        if (row.size() < static_cast<size_t>(rowCapacity_) * 4u) {
            row.resize(static_cast<size_t>(rowCapacity_) * 4u, 0);
        }
        return true;
    }

    bool drawSixel(char sixel, int repeat) {
        const int value = static_cast<unsigned char>(sixel) - 0x3F;
        int highestBit = -1;
        for (int bit = 0; bit < 6; ++bit) {
            if (value & (1 << bit)) highestBit = bit;
        }
        if (x_ + repeat > maxDimension_) return false;
        if (highestBit >= 0) {
            if (y_ + highestBit >= maxDimension_) return false;
            if (!ensure(x_ + repeat - 1, y_ + highestBit)) return false;
            const std::array<uint8_t, 3>& rgb =
                palette_[static_cast<size_t>(current_)];
            for (int dx = 0; dx < repeat; ++dx) {
                for (int bit = 0; bit <= highestBit; ++bit) {
                    if (!(value & (1 << bit))) continue;
                    std::vector<uint8_t>& row =
                        rows_[static_cast<size_t>(y_ + bit)];
                    uint8_t* pixel =
                        &row[static_cast<size_t>(x_ + dx) * 4u];
                    pixel[0] = rgb[0];
                    pixel[1] = rgb[1];
                    pixel[2] = rgb[2];
                    pixel[3] = 255;
                }
            }
            maxY_ = std::max(maxY_, y_ + highestBit + 1);
        }
        maxX_ = std::max(maxX_, x_ + repeat);
        x_ += repeat;
        return true;
    }

    SixelStatus finish(bool transparent, SixelDecoded* out) {
        const int width = std::max(rasterWidth_, maxX_);
        const int height = std::max(rasterHeight_, maxY_);
        if (width <= 0 || height <= 0) return SixelStatus::Malformed;
        if (width > maxDimension_ || height > maxDimension_) {
            return SixelStatus::TooLarge;
        }
        const size_t bytes =
            static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
        if (bytes > maxBytes_) return SixelStatus::TooLarge;

        std::vector<uint8_t> rgba(bytes, 0);
        if (!transparent) {
            // An opaque sixel clears to colour register 0 first.
            const std::array<uint8_t, 3>& bg =
                palette_[static_cast<size_t>(0)];
            for (size_t p = 0; p < bytes; p += 4) {
                rgba[p] = bg[0];
                rgba[p + 1] = bg[1];
                rgba[p + 2] = bg[2];
                rgba[p + 3] = 255;
            }
        }
        const int copyRows =
            std::min(height, static_cast<int>(rows_.size()));
        for (int y = 0; y < copyRows; ++y) {
            const std::vector<uint8_t>& row = rows_[static_cast<size_t>(y)];
            const int rowPixels = static_cast<int>(row.size() / 4u);
            const int copyCols = std::min({width, rowCapacity_, rowPixels});
            for (int x = 0; x < copyCols; ++x) {
                const uint8_t* src = &row[static_cast<size_t>(x) * 4u];
                if (src[3] == 0) continue;  // untouched: keep background
                uint8_t* dst =
                    &rgba[(static_cast<size_t>(y) * static_cast<size_t>(width) +
                           static_cast<size_t>(x)) *
                          4u];
                dst[0] = src[0];
                dst[1] = src[1];
                dst[2] = src[2];
                dst[3] = 255;
            }
        }

        out->width = width;
        out->height = height;
        out->rgba = std::move(rgba);
        return SixelStatus::Ok;
    }

    int maxDimension_ = 8192;
    size_t maxBytes_ = 0;
    std::array<std::array<uint8_t, 3>, 256> palette_{};
    int current_ = 0;
    int x_ = 0;
    int y_ = 0;
    int maxX_ = 0;
    int maxY_ = 0;
    int rasterWidth_ = 0;
    int rasterHeight_ = 0;
    int rowCapacity_ = 0;
    std::vector<std::vector<uint8_t>> rows_;
};

}  // namespace

GraphicsParser::GraphicsParser(const GraphicsLimits& limits)
    : limits_(limits) {
    if (limits_.maxDimension < 1) limits_.maxDimension = 1;
    if (limits_.maxImages < 1) limits_.maxImages = 1;
    if (limits_.maxPlacements < 1) limits_.maxPlacements = 1;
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
    const size_t limit = limits_.maxTotalBytes / 3u * 4u + 64u;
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
    const size_t limit = limits_.maxTotalBytes + 64u;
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
    const bool changed = !placements_.empty() || kittyPending_ ||
                         !apcBuffer_.empty() || !dcsBuffer_.empty();
    placements_.clear();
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

void GraphicsParser::clearImages() {
    const bool changed = !images_.empty() || !placements_.empty();
    images_.clear();
    releaseCapacity(images_);
    placements_.clear();
    releaseCapacity(placements_);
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
    } else {
        images_.rehash(images_.size());
    }
    shrinkCapacity(placements_);
}

const GraphicImage* GraphicsParser::image(uint32_t id) const {
    const auto it = images_.find(id);
    return it == images_.end() ? nullptr : &it->second;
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
        const size_t limit = limits_.maxTotalBytes / 3u * 4u + 64u;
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
    if (control.width > limits_.maxDimension ||
        control.height > limits_.maxDimension) {
        warnOnce(&warnedTooLarge_,
                 "graphics: kitty image exceeds the size cap; ignored");
        return;
    }

    const size_t pixels = static_cast<size_t>(control.width) *
                          static_cast<size_t>(control.height);
    const size_t channels = control.format == 24 ? 3u : 4u;
    const size_t sourceBytes = pixels * channels;
    if (sourceBytes > limits_.maxTotalBytes) {
        warnOnce(&warnedTooLarge_,
                 "graphics: kitty image exceeds the memory cap; ignored");
        return;
    }

    std::vector<uint8_t> decoded;
    if (!base64Decode(base64, sourceBytes, &decoded) ||
        decoded.size() != sourceBytes) {
        warnOnce(&warnedMalformed_, "graphics: malformed kitty image data");
        return;
    }

    std::vector<uint8_t> rgba(pixels * 4u);
    if (channels == 4) {
        std::memcpy(rgba.data(), decoded.data(), sourceBytes);
    } else {
        for (size_t i = 0; i < pixels; ++i) {
            rgba[i * 4u] = decoded[i * 3u];
            rgba[i * 4u + 1] = decoded[i * 3u + 1];
            rgba[i * 4u + 2] = decoded[i * 3u + 2];
            rgba[i * 4u + 3] = 255;
        }
    }

    const uint32_t id =
        control.imageId != 0 ? control.imageId : allocateImageId();
    if (!storeImage(id, control.width, control.height, std::move(rgba))) {
        return;
    }
    if (control.action == 'T') {
        placeImage(id, control.cols, control.rows, control.z);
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

    const size_t used = imageBytes_ > limits_.maxTotalBytes
                            ? limits_.maxTotalBytes
                            : imageBytes_;
    const size_t remaining = limits_.maxTotalBytes - used;
    if (remaining < 4) {
        warnOnce(&warnedTooLarge_,
                 "graphics: sixel image exceeds the memory cap; ignored");
        return;
    }

    SixelDecoder decoder(limits_.maxDimension, remaining);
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
    placeImage(id, 0, 0, 0);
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
    if (bytes == 0 || bytes > limits_.maxTotalBytes) {
        warnOnce(&warnedTooLarge_,
                 "graphics: image exceeds the memory cap; ignored");
        return false;
    }

    const auto existing = images_.find(id);
    const size_t previous = existing == images_.end()
                                ? 0
                                : existing->second.rgba.size();
    if (existing == images_.end() && images_.size() >= limits_.maxImages) {
        warnOnce(&warnedTooLarge_,
                 "graphics: image count cap reached; ignored");
        return false;
    }
    if (imageBytes_ - previous + bytes > limits_.maxTotalBytes) {
        warnOnce(&warnedTooLarge_,
                 "graphics: image exceeds the memory cap; ignored");
        return false;
    }

    GraphicImage stored;
    stored.id = id;
    stored.width = width;
    stored.height = height;
    stored.rgba = std::move(rgba);
    stored.serial = nextSerial_++;
    images_[id] = std::move(stored);
    imageBytes_ = imageBytes_ - previous + bytes;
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

void GraphicsParser::deleteImage(uint32_t id) {
    const auto it = images_.find(id);
    if (it == images_.end()) return;
    imageBytes_ -= it->second.rgba.size();
    images_.erase(it);
    removePlacementsFor(id);
    bump();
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
