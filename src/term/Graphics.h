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

// Process-wide bounds on decoded images across every pane. A pane's own
// GraphicsLimits cap applies in addition to this shared budget; crossing
// either bound evicts the least-recently-used image (with its placements)
// rather than rejecting the new one. The defaults are intentionally stricter
// than the old per-parser caps so a few panes cannot pin hundreds of MiB of
// RGBA buffers while hidden.
struct GraphicsBudgetLimits {
    size_t maxTotalBytes = 24u * 1024u * 1024u;
    size_t maxImages = 128;
};

class GraphicsParser;

// Shared budget registered by parsers that currently store images. Parsers
// without images never attach, so a plain text session allocates nothing here.
// A parser may be given its own instance (tests) or the process-wide default.
class GraphicsBudget {
public:
    explicit GraphicsBudget(const GraphicsBudgetLimits& limits = {});

    const GraphicsBudgetLimits& limits() const { return limits_; }
    size_t usedBytes() const { return usedBytes_; }
    size_t imageCount() const { return imageCount_; }

private:
    friend class GraphicsParser;
    void attach(GraphicsParser* parser);
    void detach(GraphicsParser* parser);
    void add(size_t bytes, size_t images = 1);
    void remove(size_t bytes, size_t images = 1);

    GraphicsBudgetLimits limits_;
    size_t usedBytes_ = 0;
    size_t imageCount_ = 0;
    std::vector<GraphicsParser*> parsers_;
};

// Process-wide image budget shared by every engine in the application.
GraphicsBudget& sharedGraphicsBudget();

// Bounds that keep a hostile or buggy payload from exhausting memory. The
// defaults are the production values; tests use a smaller set to exercise the
// rejection/eviction paths without allocating megabytes.
struct GraphicsLimits {
    // Largest stored image edge. Larger target displays are proportionally
    // downscaled before decoding so storage stays bounded.
    int maxDimension = 1536;
    // Input images above this edge are rejected before decode, keeping a
    // hostile header from describing an impossible source raster.
    int maxSourceDimension = 8192;
    // Largest decoded source buffer a single payload may produce. The base64
    // APC/DCS accumulation caps are derived from this value.
    size_t maxSourceBytes = 32u * 1024u * 1024u;
    // Per-pane cap on stored RGBA bytes; the shared GraphicsBudget adds the
    // cross-pane bound.
    size_t maxTotalBytes = 12u * 1024u * 1024u;
    size_t maxImages = 64;
    // Placements kept at once; the oldest is evicted beyond this.
    size_t maxPlacements = 256;
};

// Parses the graphics payloads the engine forwards from libvterm. One instance
// per terminal engine; it owns the decoded images and placements.
class GraphicsParser {
public:
    explicit GraphicsParser(const GraphicsLimits& limits = GraphicsLimits{},
                            GraphicsBudget* budget = nullptr);
    ~GraphicsParser();

    GraphicsParser(const GraphicsParser&) = delete;
    GraphicsParser& operator=(const GraphicsParser&) = delete;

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
    // partially received APC/DCS. Images no longer referenced by a placement
    // are released as well, so clearing the screen returns their bytes.
    void clearPlacements();

    // Drops every image not referenced by a current placement. Scrollback
    // eviction/clear calls this to reclaim transmit-only images.
    void releaseUnreferencedImages();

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
    // Erases one image, its placements and its budget share without bumping
    // the revision; callers bump once for the whole operation.
    void eraseImage(uint32_t id);
    void deleteImage(uint32_t id);
    uint32_t allocateImageId();
    int ceilDiv(int value, int divisor) const;
    bool oldestImage(uint32_t excludeId, uint32_t* out) const;
    void releaseBudgetIfEmpty();
    void pruneImagesWithoutPlacements();

    void bump() { ++revision_; }
    void warnOnce(bool* flag, const char* message);

    GraphicsLimits limits_;
    GraphicsBudget* budget_ = nullptr;
    int cellWidth_ = 8;
    int cellHeight_ = 16;
    int cursorCol_ = 0;
    int cursorRow_ = 0;

    std::unordered_map<uint32_t, GraphicImage> images_;
    // Recency tickets for LRU eviction (mutable so graphic() lookups from the
    // renderer refresh the same recency as placements).
    mutable std::unordered_map<uint32_t, uint64_t> imageUse_;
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
