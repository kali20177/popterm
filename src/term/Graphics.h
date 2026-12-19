// Kitty graphics and sixel decoding for the terminal core.
//
// SDL-free by design: the parser turns APC/DCS payloads into RGBA images and
// cell placements, and the engine exposes them through ScreenView. Rendering
// (SDL textures) lives in render/ImagePainter.
//
// Supported v1 subset:
//   kitty: direct base64 RGB (f=24) / RGBA (f=32), transmit (t) and
//          transmit-and-display (T), chunked transmission (m=1/m=0),
//          i=/p=/c=/r=/z=/C=, delete (a=d) by id or all.
//   sixel: palettes (#n;2;r;g;b), color selection, raster attributes,
//          repeats (!n), carriage return ($), next line (-), transparent
//          background (? and DCS P2=1). HLS palettes are not decoded.
//
// Not supported (logged once, then ignored): file/shared-memory transmission,
// PNG payloads, zlib compression, animation frames, the kitty keyboard
// protocol, and per-placement placement ids. The text cursor is never advanced
// by a placement, which is the C=1 (do-not-move) behaviour; libvterm exposes no
// public cursor setter for the other case.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace pt {

// One decoded image. RGBA8888, row-major, `width * 4` bytes per row with no
// padding. `serial` changes whenever the pixels for an id are replaced, so a
// texture cache can distinguish a re-transmit from a cache hit.
struct GraphicImage {
    uint32_t id = 0;
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
    uint64_t serial = 0;
};

// Where one image is drawn, in viewport cell coordinates.
//
// `x`/`y` are the top-left cell of the placement and are inclusive. `cols`/
// `rows` are the occupied extent and are exclusive: the placement covers
// columns [x, x + cols) and rows [y, y + rows). Rows are live-screen rows at
// the time the placement was created (0 is the top row of the live grid), so a
// placement does not follow the scrollback in v1.
struct GraphicPlacement {
    uint32_t imageId = 0;
    int x = 0;
    int y = 0;
    int cols = 1;
    int rows = 1;
    // Kitty z index. Lower values paint first; the painter sorts on it.
    int z = 0;
    bool valid = false;
};

// libvterm-like string fragment, without the libvterm dependency. `data` may
// be null when `len` is zero.
struct GraphicStringFragment {
    const char* data = nullptr;
    size_t len = 0;
    bool initial = false;
    bool final = false;

    std::string_view view() const {
        return data ? std::string_view(data, len) : std::string_view{};
    }
};

// Bounds that keep a hostile or buggy payload from exhausting memory. The
// defaults are the production values; tests use a smaller set to exercise the
// rejection paths without allocating megabytes.
struct GraphicsLimits {
    int maxDimension = 8192;
    // Total RGBA bytes across every stored image, not per image.
    size_t maxTotalBytes = 64u * 1024u * 1024u;
    size_t maxImages = 1024;
    // Placements kept at once; the oldest is evicted beyond this.
    size_t maxPlacements = 256;
};

// Parses the graphics payloads the engine forwards from libvterm. One instance
// per terminal engine; it owns the decoded images and placements.
class GraphicsParser {
public:
    explicit GraphicsParser(const GraphicsLimits& limits = GraphicsLimits{});

    // Cell metrics used to convert an image's pixel size into the default
    // cols/rows when the protocol does not carry an explicit display size.
    // Values below 1 are clamped to 1.
    void setCellSize(int width, int height);

    // Cursor cell for the next placement. The engine updates this before each
    // forwarded fragment, so a placement created by an APC/DCS lands where the
    // cursor was when the string terminated.
    void setCursor(int col, int row);

    // One APC string fragment. `initial` is true for the fragment that opens
    // a new APC and `final` for the fragment that carried ST/BEL. libvterm
    // splits a long APC across feed() calls, so a fragmented string arrives as
    // initial=true, then initial=false pieces, then initial=false final=true.
    // An APC aborted by CAN/SUB or a stray ESC produces no final fragment, so
    // the initial fragment of the next string resets any stale pending prefix.
    // Payloads that do not start with 'G' (kitty) are ignored.
    void feedApc(std::string_view payload, bool initial, bool final);

    // One DCS string fragment. The command bytes (everything through the final
    // 'q' for sixel) are supplied on every fragment; `data.initial` opens a new
    // string and `data.final` closes it.
    void feedDcs(std::string_view command, const GraphicStringFragment& data);

    // Drops every placement (ED/RIS, alternate-screen switch, resize) and any
    // partially received APC/DCS. Images remain addressable by id.
    void clearPlacements();

    // Drops every image and placement (delete-all or engine shutdown).
    void clearImages();

    // clearImages() plus parser bookkeeping; used on init/shutdown.
    void reset();

    // Drops capacity from completed/empty payload buffers and spare container
    // capacity without discarding an in-progress transmission or live images.
    void releaseIdleMemory();

    std::span<const GraphicPlacement> placements() const {
        return std::span<const GraphicPlacement>(placements_);
    }
    const GraphicImage* image(uint32_t id) const;
    size_t imageCount() const { return images_.size(); }
    size_t imageBytes() const { return imageBytes_; }

    // Bumped on every image/placement change. The engine uses it to mark a
    // frame dirty when a payload changed graphics but no text cell.
    uint64_t revision() const { return revision_; }

    const GraphicsLimits& limits() const { return limits_; }

private:
    // Kitty control data, all optional except the action (defaults to 't').
    struct KittyControl {
        char action = 't';
        int format = 32;
        char medium = 'd';
        int width = 0;
        int height = 0;
        uint32_t imageId = 0;
        uint32_t placementId = 0;
        int cols = 0;
        int rows = 0;
        int z = 0;
        int more = -1;  // -1 = absent, 0/1 = final/continuation
        char deleteWhat = 0;
        bool quiet = false;
        bool compressed = false;
        bool noCursorMove = false;
    };

    bool parseKittyControl(std::string_view control, KittyControl* out);
    void handleKittyApc(std::string_view sequence);
    void finishKittyTransmission(const KittyControl& control,
                                 std::string_view base64);
    void deleteFromKitty(const KittyControl& control);

    void handleSixel(std::string_view command, std::string_view payload);
    void placeImage(uint32_t id, int cols, int rows, int z);
    bool storeImage(uint32_t id, int width, int height,
                    std::vector<uint8_t> rgba);
    void removePlacementsFor(uint32_t id);
    void deleteImage(uint32_t id);
    uint32_t allocateImageId();
    int ceilDiv(int value, int divisor) const;

    void bump() { ++revision_; }
    void warnOnce(bool* flag, const char* message);

    GraphicsLimits limits_;
    int cellWidth_ = 8;
    int cellHeight_ = 16;
    int cursorCol_ = 0;
    int cursorRow_ = 0;

    std::unordered_map<uint32_t, GraphicImage> images_;
    std::vector<GraphicPlacement> placements_;
    size_t imageBytes_ = 0;
    // Monotonic serial for GraphicImage::serial.
    uint64_t nextSerial_ = 1;
    // Next automatically assigned image id (kitty without i=, and sixel).
    uint32_t nextAutoId_ = 1;
    uint64_t revision_ = 0;

    // Pending fragments, accumulated until the terminating ST/BEL.
    std::string apcBuffer_;
    std::string dcsBuffer_;
    std::string dcsCommand_;
    bool apcDiscard_ = false;
    bool dcsOverflow_ = false;

    // In-progress chunked kitty transmission (m=1 seen, waiting for m=0).
    bool kittyPending_ = false;
    KittyControl kittyControl_;
    std::string kittyPayload_;

    // One-shot warnings; each unsupported feature logs once per parser.
    bool warnedFile_ = false;
    bool warnedPng_ = false;
    bool warnedCompression_ = false;
    bool warnedAction_ = false;
    bool warnedFormat_ = false;
    bool warnedMalformed_ = false;
    bool warnedTooLarge_ = false;
    bool warnedUnknownKey_ = false;
};

}  // namespace pt
