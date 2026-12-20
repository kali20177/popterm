#include "term/VTermEngine.h"

#include <SDL3/SDL.h>
#include <fmt/format.h>
#include <vterm.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/Hyperlink.h"
#include "core/Log.h"
#include "core/Memory.h"

namespace pt {
namespace {

// Drops capacity from temporary/text buffers on hidden idle turns while
// preserving any data that is still live (an in-progress OSC fragment).
void releaseIdleString(std::string& text) {
    if (text.empty()) {
        releaseCapacity(text);
    } else {
        shrinkCapacity(text);
    }
}

// One cell's full grapheme cluster: the base codepoint followed by its
// combining / ZWJ codepoints. libvterm caps a cell at
// VTERM_MAX_CHARS_PER_CELL codepoints and zero-terminates the rest.
struct ClusterEntry {
    std::array<uint32_t, VTERM_MAX_CHARS_PER_CELL> cps{};
    uint8_t count = 0;

    std::span<const uint32_t> span() const {
        return std::span<const uint32_t>(cps.data(), count);
    }
};

// Cap on the live-grid cluster cache. Only cells that actually carry combining
// marks get an entry, so a full 4K terminal with accents everywhere still tops
// out far below this; the bound exists so a pathological screen cannot grow
// the side cache without limit.
constexpr size_t kMaxCachedClusters = 4096;

// Process-wide source of ScreenView::graphicsEpoch() values. Relaxed order is
// enough: an epoch is only compared for equality, never used to publish data.
std::atomic<uint64_t> nextGraphicsEpoch{1};

// A column in a scrollback line that carries a cluster. Lines are sparse: most
// of them store no clusters at all, and the serialized array stays empty.
struct HistoryCluster {
    uint32_t col = 0;
    ClusterEntry entry;
};

// One style run in a compact history line. Runs cover the stored columns
// contiguously, so each run only records its exclusive end column and the
// style; the start is the previous run's end (0 for the first).
struct HistoryStyle {
    Color fg;
    Color bg;
    uint32_t flags = 0;  // attribute bits; width and wide-right live in kinds

    friend bool operator==(const HistoryStyle&, const HistoryStyle&) = default;
};

struct StyleRun {
    uint32_t end = 0;  // exclusive column
    HistoryStyle style;
};
static_assert(sizeof(StyleRun) == 16);

// Cell kind packed at two bits per stored column. Width bits and the wide
// right-half flag are the only cell properties a style run cannot share.
enum HistoryKind : uint8_t {
    kHistoryWidth1 = 0,
    kHistoryWidth2 = 1,
    kHistoryWideRight = 2,
    kHistoryWidth0 = 3,
};

// One line pushed out of the primary screen, stored compactly as UTF-8 text
// plus style runs. Trailing blanks are not stored, so a mostly-empty line
// costs only the header and a short buffer.
//
// `data` layout (all offsets derived from the fields below):
//   [0, textBytes)              one UTF-8 base codepoint per stored column
//   [textBytes, ...)            runCount StyleRun entries (unaligned)
//   alignUp4(...)               clusterCount HistoryCluster entries
//   ...                         optional 2-bit kind bitset (hasKinds)
// The buffer comes from a small pool of evicted lines and is reused, so a
// long-running scrolling session does not churn the allocator.
struct HistoryLine {
    std::vector<uint8_t> data;
    uint32_t textBytes = 0;
    uint32_t cellCount = 0;
    uint32_t runCount = 0;
    uint32_t clusterCount = 0;
    bool hasKinds = false;
    bool continuation = false;
};

// One recorded OSC 8 link. Rows are absolute (0 = oldest history line) and
// columns are grid columns. `endRow`/`endCol` are the cursor position when the
// link closed, exclusive, with wrap corrections applied: a link that ends at
// the right edge stores endCol == cols, and one that ends just after a soft
// wrap stores the last cell of the wrapped row. A cell belongs to the link
// when it falls inside [start, end) on every covered row.
struct Hyperlink {
    int startRow = 0;
    int startCol = 0;
    int endRow = 0;
    int endCol = 0;
    std::string uri;

    bool contains(int row, int col) const {
        if (row < startRow || row > endRow) return false;
        if (startRow == endRow) {
            return col >= startCol && col < endCol;
        }
        if (row == startRow) return col >= startCol;
        if (row == endRow) return col < endCol;
        return true;
    }
};

// The link currently open on the stream. Its start is recorded in the
// pre-close absolute row space and follows history eviction like a stored
// interval.
struct OpenHyperlink {
    bool active = false;
    int startRow = 0;
    int startCol = 0;
    std::string uri;
};

// kitty keyboard protocol. Only flag 1 (disambiguate escape codes) is
// implemented: every other bit is masked out of the state, so a query never
// claims more than the engine delivers. The stack depth and eviction rule are
// the protocol's own.
constexpr uint8_t kKittyDisambiguateEscapeCodes = 0x01;
constexpr size_t kKittyStackDepth = 16;
// Longest private CSI the feed scanner keeps across writes. The protocol's
// own forms are far shorter; the cap only stops a malformed stream from
// growing the carry without bound.
constexpr size_t kMaxKittyCsiLength = 32;

// One screen buffer's kitty keyboard flag stack. The protocol keeps a separate
// stack for the primary and alternate buffers, so a full-screen program that
// pushes flags cannot change the shell's encoding after it exits. An empty
// stack means "no flags"; a push onto a full stack evicts the oldest entry.
struct KittyKeyStack {
    std::array<uint8_t, kKittyStackDepth> flags{};
    size_t depth = 0;

    uint8_t current() const { return depth > 0 ? flags[depth - 1] : 0; }

    void push(uint8_t requested) {
        if (depth == flags.size()) {
            std::copy(flags.begin() + 1, flags.end(), flags.begin());
            --depth;
        }
        flags[depth++] = requested & kKittyDisambiguateEscapeCodes;
    }

    void pop(size_t count) {
        if (count == 0) count = 1;
        // Popping the last entry empties the stack, which resets the flags.
        depth = count >= depth ? 0 : depth - count;
    }

    // CSI = flags ; mode u: 1 replaces, 2 ORs in the requested bits and 3
    // clears them. Unknown modes leave the entry alone.
    void set(uint8_t requested, int mode) {
        if (depth == 0) push(0);
        const uint8_t masked = requested & kKittyDisambiguateEscapeCodes;
        uint8_t& top = flags[depth - 1];
        switch (mode) {
            case 1: top = masked; break;
            case 2: top |= masked; break;
            case 3: top &= static_cast<uint8_t>(~masked); break;
            default: break;
        }
    }
};

// OSC 9 ("9;MESSAGE") and OSC 777 ("777;notify;TITLE;BODY") desktop
// notifications.
//
// libvterm hands the payload after the command's semicolon over in fragments,
// so the parser splits it as the bytes arrive instead of joining the whole
// payload first: a program that never terminates the string would otherwise
// grow the buffer without bound. OSC 9 keeps every byte after the first
// semicolon in the body. OSC 777 is split on the first two semicolons of its
// payload, so a body may contain ';'; a missing separator is a malformed
// sequence and produces no notification. Each field is capped at
// kMaxNotificationBytes and a longer one is truncated, not rejected.
constexpr size_t kMaxNotifications = 16;
constexpr size_t kMaxNotificationBytes = 4096;
// The only 777 subcommand this engine understands; nothing longer can match
// it, so the field never needs room for more than its own spelling.
constexpr size_t kMaxNotificationSubcommandBytes = 32;
constexpr std::string_view kNotificationSubcommand = "notify";

// Drops a trailing incomplete UTF-8 sequence. The byte cap can cut a
// multi-byte character in half, and the platform APIs accept valid UTF-8 only.
std::string completeUtf8Prefix(std::string text) {
    size_t lead = text.size();
    for (size_t back = 1; back <= 4 && back <= text.size(); ++back) {
        const unsigned char byte =
            static_cast<unsigned char>(text[text.size() - back]);
        if ((byte & 0xC0) != 0x80) {
            lead = text.size() - back;
            break;
        }
    }
    if (lead == text.size()) return text;  // no multibyte tail
    const unsigned char leadByte = static_cast<unsigned char>(text[lead]);
    size_t expected = 0;
    if (leadByte < 0x80) {
        expected = 1;
    } else if ((leadByte & 0xE0) == 0xC0) {
        expected = 2;
    } else if ((leadByte & 0xF0) == 0xE0) {
        expected = 3;
    } else if ((leadByte & 0xF8) == 0xF0) {
        expected = 4;
    }
    if (expected == 0 || text.size() - lead < expected) text.resize(lead);
    return text;
}

struct NotificationParser {
    enum class Stage { Subcommand, Title, Body };

    bool osc777 = false;
    Stage stage = Stage::Body;
    std::string subcommand;
    std::string title;
    std::string body;
    bool subcommandOverflow = false;

    // `isOsc777` selects the three-field form; OSC 9 starts directly in the
    // body stage, because its first semicolon already belongs to the command.
    void begin(bool isOsc777) {
        osc777 = isOsc777;
        stage = isOsc777 ? Stage::Subcommand : Stage::Body;
        subcommand.clear();
        title.clear();
        body.clear();
        subcommandOverflow = false;
    }

    void reset() { begin(false); }

    void releaseIdleMemory() {
        releaseIdleString(subcommand);
        releaseIdleString(title);
        releaseIdleString(body);
    }

    void append(std::string_view bytes) {
        for (const char ch : bytes) {
            switch (stage) {
                case Stage::Subcommand:
                    if (ch == ';') {
                        stage = Stage::Title;
                    } else if (subcommand.size() <
                               kMaxNotificationSubcommandBytes) {
                        subcommand.push_back(ch);
                    } else {
                        subcommandOverflow = true;
                    }
                    break;
                case Stage::Title:
                    if (ch == ';') {
                        stage = Stage::Body;
                    } else if (title.size() < kMaxNotificationBytes) {
                        title.push_back(ch);
                    }
                    break;
                case Stage::Body:
                    if (body.size() < kMaxNotificationBytes) {
                        body.push_back(ch);
                    }
                    break;
            }
        }
    }

    // Turns the accumulated string into one notification. A 777 payload only
    // counts when its subcommand is "notify" and both separators arrived, so
    // an unknown subcommand and a truncated payload stay silent. An empty
    // title and body is not worth a system alert.
    std::optional<VTermEngine::Notification> finish() {
        if (osc777) {
            if (stage != Stage::Body) return std::nullopt;
            if (subcommandOverflow ||
                subcommand != kNotificationSubcommand) {
                return std::nullopt;
            }
        }
        if (title.empty() && body.empty()) return std::nullopt;
        return VTermEngine::Notification{
            .title = completeUtf8Prefix(std::move(title)),
            .body = completeUtf8Prefix(std::move(body)),
        };
    }
};

struct Core {
    // Unique per engine construction within the process; see
    // ScreenView::graphicsEpoch(). Zero is reserved for backends that do not
    // override it, so the counter starts at 1.
    uint64_t graphicsEpoch = 0;
    VTerm* vt = nullptr;
    VTermScreen* screen = nullptr;
    VTermState* state = nullptr;
    int cols = 0;
    int rows = 0;
    VTermEngine::OutputFn output;
    std::vector<uint8_t> rowDirty;
    // Reusable row materialisation for ScreenView::row(). Sized to the grid
    // once and reused: steady-state painting performs no row allocation.
    mutable std::vector<Cell> rowScratch;
    uint64_t generation = 0;
    TermModes modes;
    // cursorVisible mirrors modes.cursorVisible; TermModes has no blink field
    // but the renderer needs one.
    bool cursorVisible = true;
    bool cursorBlink = true;

    // Scrollback. Charged by each line's serialized buffer plus a per-line
    // overhead. Evicted line buffers go back to a bounded pool.
    std::deque<HistoryLine> history;
    size_t historyBytes = 0;
    size_t historyLimit = 8u * 1024u * 1024u;
    std::vector<std::vector<uint8_t>> linePool;
    size_t linePoolBytes = 0;
    int scrollOffset = 0;

    std::string title;
    int bells = 0;

    // Desktop notifications parsed from OSC 9 / OSC 777, oldest first, and
    // the payload of the string currently arriving. The application drains
    // the queue; nothing here touches the screen.
    std::deque<VTermEngine::Notification> notifications;
    NotificationParser notification;

    // Last working directory reported through OSC 7, percent-decoded. Only
    // init()/shutdown() clear it: switching to the alternate screen and back
    // must not forget where the shell is.
    std::string workingDirectory;

    // OSC 133 shell-integration marks, ascending by absolute row. Anchored
    // at record time as historyLines() + cursor row and kept correct by the
    // eviction/remap paths below; see core/CommandMark.h.
    std::vector<CommandMark> marks;

    // Pending OSC 133 payload. The state layer does not know command 133, so
    // its fragments arrive through the unrecognised-OSC fallback and must be
    // accumulated until the terminating BEL/ST. A pending payload that grows
    // past the cap is discarded at the final fragment instead of matched.
    std::string osc133;
    bool osc133Overflow = false;

    // Pending OSC 7 payload. Same fragment mechanics as OSC 133; the raw
    // payload cap is roomier because a fully percent-encoded path is up to
    // three times its decoded length.
    std::string osc7;
    bool osc7Overflow = false;

    // OSC 8 hyperlinks, newest last. Bounds and the URI policy live in
    // core/Hyperlink.h. The open link is not in the vector until it closes;
    // it is kept in sync by the eviction and reflow paths before that.
    std::vector<Hyperlink> hyperlinks;
    OpenHyperlink openHyperlink;
    bool hyperlinkLimitWarned = false;

    // Feed-path carry for OSC 8. `osc8Pending` starts at an ESC that may be
    // the beginning of "ESC ] 8 ;" and extends through an unterminated
    // payload; the next feed prepends it. `osc8Discarding` is set when an
    // unterminated payload outgrew kMaxOsc8PayloadBytes: its bytes are dropped
    // until the terminator so a hostile stream cannot grow the buffer.
    std::string osc8Pending;
    bool osc8Discarding = false;

    // Feed-path carry for a possible kitty keyboard sequence cut off by the
    // end of a feed. Only one of the two carries can be non-empty: both start
    // at an ESC and the tail of a feed has a single sequence start.
    std::string kittyPending;

    // Keyboard protocol state. The stacks are per screen buffer and the
    // modifyOtherKeys level is terminal-wide; see keyEvent(). Both are
    // mirrored into modes so modes() reports the values in force. init() and
    // shutdown() clear them; a runtime hard reset (RIS) deliberately does not
    // in this batch, so a program that exits without popping leaves the flags
    // in place until the buffer changes or the session ends. Popping the
    // stack is the documented way back.
    KittyKeyStack kittyPrimary;
    KittyKeyStack kittyAlt;
    int modifyOtherKeys = 0;

    // True while vterm_set_size() re-wraps the buffers. History evictions
    // during the reflow defer their mark shift until the grid remap has run,
    // because the remap's output lives in the pre-eviction row space.
    bool reflowInProgress = false;
    int reflowEvictedLines = 0;

    // Monotonic count of rows evicted from the front of history (including the
    // historyLimit == 0 case, where the discarded line still shifts the live
    // rows down). App keeps an absolute-row selection anchored across
    // evictions with this; historyLines() cannot tell because it stops
    // changing once the byte budget is full.
    uint64_t evictedLines = 0;

    // Kitty/sixel state. Placements are created from the cursor position at
    // parse time and cleared on ED/RIS, alt-screen switches and resizes.
    GraphicsParser graphics;

    // Tail of the last feed, so a full-screen erase split across two writes is
    // still noticed. libvterm handles ED/RIS inside the state layer and offers
    // no screen-callback hook, so the engine scans the byte stream instead.
    std::string clearCarry;

    // Defaults from config; DECSCUSR overrides them at runtime.
    int defaultShape = 1;
    bool defaultBlink = true;

    // Injected by the platform layer; kept outside the vterm objects so it can
    // be set before init() and survives a session re-initialisation.
    VTermEngine::OptionKeyMode optionKeyMode =
        VTermEngine::OptionKeyMode::Native;

    // OSC 52 clipboard policy and hooks. The policy survives shutdown() like
    // the Option-key mode; the hooks do not, because they reference the
    // application object that owns this engine.
    Osc52Mode osc52Mode = Osc52Mode::Write;
    VTermEngine::ClipboardWriteFn clipboardWrite;
    VTermEngine::ClipboardReadFn clipboardRead;

    // Decoded OSC 52 payload. libvterm has already removed the base64 and
    // delivers the bytes in fragments; these fields join them across calls and
    // cap the whole transfer at 1 MiB. `selectionBuffer` is the scratch buffer
    // libvterm requires for decoding and for encoding query replies.
    std::string osc52Payload;
    bool osc52Overflow = false;
    std::array<char, 4096> selectionBuffer{};

    // Grapheme cluster side cache for the live grid, keyed by absolute row
    // (historyLines() + gridY) and column. Only cells with extra codepoints are
    // stored, and every content mutation clears the map, so an entry can never
    // be read against a row that has since moved. Mutable because the
    // read-only accessors populate it lazily.
    mutable std::unordered_map<uint64_t, ClusterEntry> clusters;
    // Per live row scan state: 0 = not scanned, 1 = scanned, no clusters,
    // 2 = scanned, clusters present. Turns the per-cell lookup into a vector
    // test for the overwhelmingly common cluster-free row.
    mutable std::vector<uint8_t> clusterRows;
};

// Charged per line on top of its buffer: the HistoryLine header, allocator
// bookkeeping/alignment and the deque slot. The allowance stays conservative
// so the scrollback budget remains an upper bound on resident memory rather
// than only on payload bytes.
constexpr size_t kHistoryLineOverhead = sizeof(HistoryLine) + 48;
// The pool only needs to absorb steady-state churn and short eviction bursts;
// keeping full cleared scrollback in it would just retain memory the budget
// already dropped.
constexpr size_t kHistoryPoolMaxLines = 64;
constexpr size_t kHistoryPoolMaxBytes = 128u * 1024u;

// The flag stack of the buffer that is currently displayed.
KittyKeyStack& activeKittyStack(Core& c) {
    return c.modes.altScreen ? c.kittyAlt : c.kittyPrimary;
}

// Keeps the observable copies in TermModes in step with the protocol state.
void publishKeyProtocolModes(Core& c) {
    c.modes.kittyFlags = activeKittyStack(c).current();
    c.modes.modifyOtherKeys = c.modifyOtherKeys;
}

// Writes one complete sequence to the PTY. Going through the same hook as
// libvterm's own output keeps key bytes and protocol replies in stream order.
void emitSequence(const Core& c, std::string_view bytes) {
    if (c.output && !bytes.empty()) c.output(bytes);
}

Cell blankCell() { return Cell{}; }

inline size_t alignUp4(size_t value) { return (value + 3u) & ~size_t{3}; }

size_t historyRunOffset(const HistoryLine& line) { return line.textBytes; }

size_t historyClusterOffset(const HistoryLine& line) {
    return alignUp4(historyRunOffset(line) +
                    static_cast<size_t>(line.runCount) * sizeof(StyleRun));
}

size_t historyKindOffset(const HistoryLine& line) {
    return historyClusterOffset(line) +
           static_cast<size_t>(line.clusterCount) * sizeof(HistoryCluster);
}

size_t historyLineBytes(const HistoryLine& line) {
    // Capacity, not size: a reused buffer keeps its allocation, and the byte
    // budget must account for the memory actually held.
    return kHistoryLineOverhead + line.data.capacity();
}

void releaseHistoryBuffer(Core& c, std::vector<uint8_t>&& buffer) {
    buffer.clear();
    const size_t capacity = buffer.capacity();
    if (capacity == 0) return;
    // A buffer that cannot fit the current budget must not sit in the pool:
    // taking it again would charge the same rejected capacity forever.
    if (c.historyLimit == 0 ||
        kHistoryLineOverhead + capacity > c.historyLimit) {
        return;
    }
    if (c.linePool.size() >= kHistoryPoolMaxLines) return;
    if (c.linePoolBytes + capacity > kHistoryPoolMaxBytes) return;
    c.linePoolBytes += capacity;
    c.linePool.push_back(std::move(buffer));
}

std::vector<uint8_t> takeHistoryBuffer(Core& c, size_t needed) {
    size_t best = c.linePool.size();
    for (size_t i = 0; i < c.linePool.size(); ++i) {
        const size_t capacity = c.linePool[i].capacity();
        if (capacity < needed) continue;
        // Avoid charging a small line for an oversized allocation.
        if (capacity > needed * 2 + 1024) continue;
        if (c.historyLimit == 0 ||
            kHistoryLineOverhead + capacity > c.historyLimit) {
            continue;
        }
        if (best == c.linePool.size() ||
            capacity < c.linePool[best].capacity()) {
            best = i;
        }
    }
    if (best == c.linePool.size()) return {};
    std::vector<uint8_t> out = std::move(c.linePool[best]);
    if (best + 1 != c.linePool.size()) {
        c.linePool[best] = std::move(c.linePool.back());
    }
    c.linePool.pop_back();
    c.linePoolBytes -= out.capacity();
    out.clear();
    return out;
}

uint8_t historyKindAt(const HistoryLine& line, uint32_t col) {
    if (!line.hasKinds) return kHistoryWidth1;
    const size_t byte = historyKindOffset(line) + (col >> 2);
    return static_cast<uint8_t>((line.data[byte] >> ((col & 3u) * 2u)) & 3u);
}

void setHistoryKind(HistoryLine& line, uint32_t col, uint8_t kind) {
    const size_t byte = historyKindOffset(line) + (col >> 2);
    const uint32_t shift = (col & 3u) * 2u;
    line.data[byte] = static_cast<uint8_t>(
        (line.data[byte] & ~(3u << shift)) | ((kind & 3u) << shift));
}

const HistoryCluster* historyClusters(const HistoryLine& line) {
    if (line.clusterCount == 0) return nullptr;
    return reinterpret_cast<const HistoryCluster*>(line.data.data() +
                                                   historyClusterOffset(line));
}

StyleRun historyRunAt(const HistoryLine& line, uint32_t index) {
    StyleRun run;
    std::memcpy(&run,
                line.data.data() + historyRunOffset(line) +
                    static_cast<size_t>(index) * sizeof(StyleRun),
                sizeof(run));
    return run;
}

HistoryStyle historyStyleForCell(const Cell& cell) {
    HistoryStyle style;
    style.fg = cell.fg;
    style.bg = cell.bg;
    style.flags = cell.flags & ~(std::to_underlying(kCellWidthMask) |
                                 std::to_underlying(kCellWideRight));
    return style;
}

uint8_t historyKindForCell(const Cell& cell) {
    if (cell.isWideRight()) return kHistoryWideRight;
    switch (cell.width()) {
        case 2: return kHistoryWidth2;
        case 0: return kHistoryWidth0;
        default: return kHistoryWidth1;
    }
}

Cell cellFromHistory(uint32_t cp, uint8_t kind, const HistoryStyle& style) {
    Cell out;
    out.cp = cp;
    out.fg = style.fg;
    out.bg = style.bg;
    uint32_t flags = style.flags;
    switch (kind) {
        case kHistoryWidth2: flags |= 2u; break;
        case kHistoryWideRight: flags |= kCellWideRight; break;
        case kHistoryWidth0: break;
        default: flags |= 1u; break;
    }
    out.flags = flags;
    return out;
}

uint64_t clusterKey(int absoluteRow, int col) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(absoluteRow)) << 32) |
           static_cast<uint32_t>(col);
}

void clearClusters(Core& c) {
    c.clusters.clear();
    std::fill(c.clusterRows.begin(), c.clusterRows.end(), uint8_t{0});
}

// Erase detector. libvterm handles ED/EL and RIS inside the state layer and
// gives the screen callbacks no erase hook, so the engine watches the raw
// bytes and drops graphic placements before they are parsed. `carry` holds the
// tail of the previous write so a sequence split across two write() calls
// still matches.
//
// Partial erases (ED 0/1/2, EL 0/1/2, and the parameterless CSI J / CSI K
// forms) drop every placement, not just the ones intersecting the erased
// region. v1 has no rectangle bookkeeping for placements and this is the
// conservative direction: clearing too much only costs a re-transmit, while
// leaving a placement painted over erased cells corrupts the display. This is
// a narrow heuristic overall: the only false positives are those byte
// sequences appearing inside a string payload, which real terminal
// applications do not send.
//
// The full-screen and reset kinds also drive OSC 8 interval invalidation:
// ED 2 only erases the live grid, while RIS resets the whole terminal. ED 3
// is not listed because libvterm reports it through sb_clear (the scrollback
// eviction path), not as a screen erase.
enum class EraseKind { Partial, FullScreen, Reset };

struct ErasePattern {
    std::string_view bytes;
    EraseKind kind;
};

struct EraseScanResult {
    bool any = false;
    bool fullScreen = false;
    bool reset = false;
};

EraseScanResult scanEraseSequences(std::string* carry, std::string_view bytes) {
    static constexpr ErasePattern kPatterns[] = {
        // Full-screen clears and the hard reset.
        {"\x1b[2J", EraseKind::FullScreen},
        {"\x1b[?2J", EraseKind::FullScreen},
        {"\x1b" "c", EraseKind::Reset},
        // Partial display / line erases.
        {"\x1b[J", EraseKind::Partial},
        {"\x1b[0J", EraseKind::Partial},
        {"\x1b[1J", EraseKind::Partial},
        {"\x1b[K", EraseKind::Partial},
        {"\x1b[0K", EraseKind::Partial},
        {"\x1b[1K", EraseKind::Partial},
        {"\x1b[2K", EraseKind::Partial},
    };
    EraseScanResult result;
    const auto note = [&result](EraseKind kind) {
        result.any = true;
        if (kind == EraseKind::FullScreen) result.fullScreen = true;
        if (kind == EraseKind::Reset) result.reset = true;
    };
    if (bytes.empty()) return result;

    bool found = false;
    for (const ErasePattern& pattern : kPatterns) {
        if (bytes.find(pattern.bytes) != std::string_view::npos) {
            found = true;
            note(pattern.kind);
        }
    }
    if (!found && !carry->empty()) {
        std::string probe = *carry;
        probe.append(bytes.data(), std::min<size_t>(bytes.size(), 4));
        for (const ErasePattern& pattern : kPatterns) {
            if (probe.find(pattern.bytes) != std::string::npos) {
                note(pattern.kind);
            }
        }
    }

    // Only the last few bytes of this write (plus the old carry when the write
    // is very short) can be the start of a sequence continued next time.
    std::string tail;
    if (bytes.size() >= 4) {
        tail.assign(bytes.data() + bytes.size() - 4, 4);
    } else {
        tail = *carry;
        tail.append(bytes.data(), bytes.size());
        if (tail.size() > 8) tail.erase(0, tail.size() - 8);
    }
    std::string next;
    for (const ErasePattern& pattern : kPatterns) {
        const std::string_view text = pattern.bytes;
        const size_t maxSuffix = std::min(text.size() - 1, tail.size());
        for (size_t len = maxSuffix; len > 0; --len) {
            if (tail.compare(tail.size() - len, len, text.substr(0, len)) ==
                0) {
                if (len > next.size()) next = tail.substr(tail.size() - len);
                break;
            }
        }
    }
    *carry = std::move(next);
    return result;
}

// A cell that a clear-to-end-of-line would leave behind. Only these are
// trimmed from the end of a history line.
bool isBlank(const Cell& c) {
    return c.cp == ' ' && c.fg.isDefaultFg() && c.bg.isDefaultBg() &&
           (c.flags & ~std::to_underlying(kCellWidthMask)) == 0 &&
           c.width() == 1;
}

Color fromVTermColor(const VTermColor& c) {
    if (VTERM_COLOR_IS_DEFAULT_FG(&c)) return Color::defaultFg();
    if (VTERM_COLOR_IS_DEFAULT_BG(&c)) return Color::defaultBg();
    if (VTERM_COLOR_IS_INDEXED(&c)) return Color::palette(c.indexed.idx);
    return Color::rgb(c.rgb.red, c.rgb.green, c.rgb.blue);
}

VTermColor toVTermColor(const Color& c) {
    VTermColor out{};
    switch (c.kind()) {
        case Color::kPalette:
            out.type = VTERM_COLOR_INDEXED;
            out.indexed.idx = static_cast<uint8_t>(c.index());
            break;
        case Color::kRgb:
            out.type = VTERM_COLOR_RGB;
            out.rgb.red = static_cast<uint8_t>((c.rgbValue() >> 16) & 0xFFu);
            out.rgb.green = static_cast<uint8_t>((c.rgbValue() >> 8) & 0xFFu);
            out.rgb.blue = static_cast<uint8_t>(c.rgbValue() & 0xFFu);
            break;
        case Color::kDefaultFg:
            out.type = VTERM_COLOR_DEFAULT_FG;
            break;
        case Color::kDefaultBg:
            out.type = VTERM_COLOR_DEFAULT_BG;
            break;
    }
    return out;
}

Cell cellFromVTerm(const VTermScreenCell& vc) {
    Cell out;
    // libvterm marks the right half of a wide glyph with UINT32_MAX and a
    // width of 1, so width <= 0 alone is not enough to detect it.
    const bool wideRight =
        vc.chars[0] == static_cast<uint32_t>(-1) || vc.width <= 0;
    out.cp = (vc.chars[0] == 0 || vc.chars[0] == static_cast<uint32_t>(-1))
                 ? ' '
                 : vc.chars[0];

    uint32_t flags = 0;
    if (wideRight) {
        flags |= kCellWideRight;
    } else if (vc.width >= 2) {
        flags |= 2u;
    } else {
        flags |= 1u;
    }
    if (vc.attrs.bold) flags |= kCellBold;
    if (vc.attrs.italic) flags |= kCellItalic;
    if (vc.attrs.underline != VTERM_UNDERLINE_OFF) flags |= kCellUnderline;
    if (vc.attrs.blink) flags |= kCellBlink;
    if (vc.attrs.reverse) flags |= kCellReverse;
    if (vc.attrs.strike) flags |= kCellStrike;
    if (vc.attrs.conceal) flags |= kCellDim;

    out.flags = flags;
    out.fg = fromVTermColor(vc.fg);
    out.bg = fromVTermColor(vc.bg);
    return out;
}

// Copies the full grapheme cluster of `vc` into `out`: the base codepoint
// first, then the combining marks / ZWJ codepoints libvterm merged into the
// cell. Returns false when the cell has no extras -- a blank cell, a wide-cell
// right half (chars[0] == -1) or a plain single-codepoint glyph -- so the
// caller can leave the fast path untouched.
bool clusterFromVTerm(const VTermScreenCell& vc, ClusterEntry* out) {
    if (vc.chars[0] == 0 || vc.chars[0] == static_cast<uint32_t>(-1)) {
        return false;
    }
    if (vc.chars[1] == 0) return false;

    ClusterEntry entry;
    size_t count = 0;
    // vterm_screen_get_cell() stops at the zero terminator but leaves the rest
    // of the caller's array untouched, so bounds are the only stop condition.
    for (; count < entry.cps.size() && vc.chars[count]; ++count) {
        entry.cps[count] = vc.chars[count];
    }
    entry.count = static_cast<uint8_t>(count);
    if (entry.count < 2) return false;
    *out = entry;
    return true;
}

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFFu) return;
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

size_t historyCodepointLength(uint32_t cp) {
    if (cp > 0x10FFFFu) cp = 0xFFFDu;
    if (cp < 0x80u) return 1;
    if (cp < 0x800u) return 2;
    if (cp < 0x10000u) return 3;
    return 4;
}

// Encodes one stored cell's base codepoint. libvterm only produces Unicode
// scalar values; an out-of-range value is replaced with U+FFFD so the column
// still occupies a decodable cell.
size_t encodeHistoryCodepoint(uint8_t* out, uint32_t cp) {
    if (cp == 0) {
        out[0] = 0;
        return 1;
    }
    if (cp > 0x10FFFFu) cp = 0xFFFDu;
    if (cp < 0x80u) {
        out[0] = static_cast<uint8_t>(cp);
        return 1;
    }
    if (cp < 0x800u) {
        out[0] = static_cast<uint8_t>(0xC0u | (cp >> 6));
        out[1] = static_cast<uint8_t>(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        out[0] = static_cast<uint8_t>(0xE0u | (cp >> 12));
        out[1] = static_cast<uint8_t>(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = static_cast<uint8_t>(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = static_cast<uint8_t>(0xF0u | (cp >> 18));
    out[1] = static_cast<uint8_t>(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = static_cast<uint8_t>(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = static_cast<uint8_t>(0x80u | (cp & 0x3Fu));
    return 4;
}

void trimTrailingSpaces(std::string& s) {
    while (!s.empty() && s.back() == ' ') s.pop_back();
}

// Decodes one UTF-8 codepoint from `s` at byte offset `i`. Malformed input
// yields U+FFFD with a length of one byte, so a scan always advances. This
// stays local instead of using SDL_StepUTF8 because ScreenView::search() is
// part of the SDL-free terminal core.
struct Utf8Codepoint {
    uint32_t cp = 0xFFFD;
    size_t len = 1;
};

Utf8Codepoint decodeUtf8(std::string_view s, size_t i) {
    const auto byte = [&](size_t k) {
        return static_cast<unsigned char>(s[k]);
    };
    Utf8Codepoint d;
    if (i >= s.size()) return d;

    const unsigned char c = byte(i);
    if (c < 0x80) {
        d.cp = c;
        d.len = 1;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size() &&
               (byte(i + 1) & 0xC0) == 0x80) {
        d.cp = ((c & 0x1Fu) << 6) | (byte(i + 1) & 0x3Fu);
        d.len = 2;
    } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size() &&
               (byte(i + 1) & 0xC0) == 0x80 &&
               (byte(i + 2) & 0xC0) == 0x80) {
        d.cp = ((c & 0x0Fu) << 12) | ((byte(i + 1) & 0x3Fu) << 6) |
               (byte(i + 2) & 0x3Fu);
        d.len = 3;
    } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size() &&
               (byte(i + 1) & 0xC0) == 0x80 &&
               (byte(i + 2) & 0xC0) == 0x80 &&
               (byte(i + 3) & 0xC0) == 0x80) {
        d.cp = ((c & 0x07u) << 18) | ((byte(i + 1) & 0x3Fu) << 12) |
               ((byte(i + 2) & 0x3Fu) << 6) | (byte(i + 3) & 0x3Fu);
        d.len = 4;
    }
    return d;
}

// One decoded cell of a compact history line.
struct HistoryCell {
    uint32_t cp = ' ';
    uint8_t kind = kHistoryWidth1;
    HistoryStyle style;
};

// Sequential reader over a HistoryLine. Text codepoints, style runs, kinds
// and clusters all advance by column, so every consumer walks one coordinate
// at a time without duplicating the storage layout.
class HistoryCursor {
public:
    explicit HistoryCursor(const HistoryLine& line)
        : line_(line),
          text_(line.textBytes == 0
                    ? std::string_view{}
                    : std::string_view(
                          reinterpret_cast<const char*>(line.data.data()),
                          line.textBytes)) {}

    bool next(HistoryCell* out) {
        if (col_ >= line_.cellCount) return false;
        const Utf8Codepoint decoded = decodeUtf8(text_, textPos_);
        textPos_ += decoded.len;
        while (col_ >= runEnd_) loadRun();
        out->cp = decoded.cp;
        out->kind = historyKindAt(line_, col_);
        out->style = style_;
        ++col_;
        return true;
    }

private:
    void loadRun() {
        if (runIndex_ >= line_.runCount) {
            runEnd_ = line_.cellCount;
            return;
        }
        const StyleRun run = historyRunAt(line_, runIndex_++);
        style_ = run.style;
        runEnd_ = run.end;
    }

    const HistoryLine& line_;
    std::string_view text_;
    size_t textPos_ = 0;
    uint32_t col_ = 0;
    uint32_t runIndex_ = 0;
    uint32_t runEnd_ = 0;
    HistoryStyle style_{};
};

// Index of the first stored cluster at or after column `col`.
uint32_t findHistoryCluster(const HistoryLine& line, uint32_t col) {
    if (line.clusterCount == 0) return 0;
    const HistoryCluster* clusters = historyClusters(line);
    const HistoryCluster* it = std::lower_bound(
        clusters, clusters + line.clusterCount, col,
        [](const HistoryCluster& cluster, uint32_t target) {
            return cluster.col < target;
        });
    return static_cast<uint32_t>(it - clusters);
}

std::vector<uint32_t> decodeQuery(std::string_view query) {
    std::vector<uint32_t> cps;
    cps.reserve(query.size());
    for (size_t i = 0; i < query.size();) {
        const Utf8Codepoint d = decodeUtf8(query, i);
        cps.push_back(d.cp);
        i += d.len;
    }
    return cps;
}

// ASCII case folding only: A-Z become a-z, every other codepoint is unchanged.
uint32_t foldAscii(uint32_t cp) {
    return (cp >= 'A' && cp <= 'Z') ? cp + ('a' - 'A') : cp;
}

// Materialises one logical line -- the codepoint sequence the user sees when
// soft-wrapped rows are read as one line -- for search. Rows are joined
// without a separator. Wide-cell right halves and zero-width cells are
// skipped, so every entry has a real start column and the inclusive end column
// of the cell it came from. Row segments record which absolute row each
// codepoint came from, so a match can be reported as start row/column plus end
// row/column.
struct SearchLine {
    struct Segment {
        int row = 0;
        size_t begin = 0;  // index of the first codepoint from this row
    };

    std::vector<uint32_t> cps;
    std::vector<int> startCols;
    std::vector<int> endCols;
    std::vector<Segment> segments;

    void clear() {
        cps.clear();
        startCols.clear();
        endCols.clear();
        segments.clear();
    }

    void beginRow(int absRow) {
        segments.push_back(Segment{absRow, cps.size()});
    }

    void append(const Cell& cell, int col) {
        append(cell.cp, col,
               cell.isWideRight() ? 0 : static_cast<int>(cell.width()));
    }

    void append(uint32_t cp, int col, int width) {
        if (width <= 0) return;
        cps.push_back(cp);
        startCols.push_back(col);
        endCols.push_back(col + width - 1);
    }

    // Segment holding codepoint `index`, which must be a live index. Segments
    // are ordered by begin; a row that stored no codepoints (an all-blank
    // scrollback continuation line) shares its begin with the next segment, so
    // upper_bound lands on the row that actually owns the codepoint.
    const Segment& segmentAt(size_t index) const {
        const auto it = std::upper_bound(
            segments.begin(), segments.end(), index,
            [](size_t i, const Segment& segment) { return i < segment.begin; });
        return *(it - 1);
    }
};

// Row cap for commandInputText(): a tooltip folds to three lines, so a
// pathological pasted command never needs more rows than this scanned per
// hover frame; the fold's ellipsis hides the truncation either way.
constexpr int kMaxCommandInputRows = 64;

// Row cap for commandOutputText(): the preview shows the output's tail, so a
// multi-megabyte build log only costs this many row reads per hover frame.
constexpr int kMaxCommandOutputRows = 64;

// True when absolute row `absRow` continues the row above it (a soft wrap):
// the continuation flag lives on the wrapped-to row, in the history line or
// in the live grid's line info. Absolute rows are the mark space, so the
// hover preview can read them wherever the viewport sits.
bool absRowWrapped(const Core& c, int absRow) {
    const int historyCount = static_cast<int>(c.history.size());
    if (absRow < historyCount) {
        return absRow >= 0 &&
               c.history[static_cast<size_t>(absRow)].continuation;
    }
    const int gridY = absRow - historyCount;
    if (!c.state || gridY < 0 || gridY >= c.rows) return false;
    const VTermLineInfo* info = vterm_state_get_lineinfo(c.state, gridY);
    return info && info->continuation;
}

// True when absolute row `absRow` continues the logical line above it: the
// row carries a soft-wrap continuation flag and belongs to the same buffer.
// The alternate screen's first live row is a different buffer from the
// primary history, so its stored flag must not glue the two screens together.
bool absRowContinuesPrevious(const Core& c, int absRow) {
    const int historyCount = static_cast<int>(c.history.size());
    if (absRow <= 0) return false;
    if (c.modes.altScreen && absRow == historyCount) return false;
    return absRowWrapped(c, absRow);
}

// Appends the visible text of one absolute row slice [fromCol, toCol) to
// `out`, reading the row the same way search() does: history lines from the
// deque, live-grid rows (alt screen included) from vterm_screen_get_cell.
// Wide-cell right halves and zero-width cells are skipped, and the extra
// codepoints of a cell's grapheme cluster ride along after the base, exactly
// like toUtf8() copies a selection. `padMissing` restores the blanks a
// history line no longer stores at its tail; selection copies need them to
// keep a soft-wrap seam intact.
void appendAbsRowText(const Core& c, int absRow, int fromCol, int toCol,
                      std::string* out, bool padMissing = false) {
    if (absRow < 0 || fromCol >= toCol) return;
    const int historyCount = static_cast<int>(c.history.size());
    if (absRow < historyCount) {
        const HistoryLine& line = c.history[static_cast<size_t>(absRow)];
        const int stored = static_cast<int>(line.cellCount);
        const int count = padMissing ? std::min(toCol, c.cols)
                                     : std::min(toCol, stored);
        const int start = std::max(0, fromCol);
        if (start >= count) return;
        const int storedEnd = std::min(count, stored);
        const HistoryCluster* clusters = historyClusters(line);
        uint32_t ci = findHistoryCluster(line, static_cast<uint32_t>(start));
        if (start < storedEnd) {
            HistoryCursor cursor(line);
            HistoryCell cell;
            for (int x = 0; x < start; ++x) cursor.next(&cell);
            for (int x = start; x < storedEnd; ++x) {
                if (!cursor.next(&cell)) break;
                if (cell.kind == kHistoryWideRight ||
                    cell.kind == kHistoryWidth0) {
                    continue;
                }
                appendUtf8(*out, cell.cp == 0 ? ' ' : cell.cp);
                while (ci < line.clusterCount &&
                       clusters[ci].col < static_cast<uint32_t>(x)) {
                    ++ci;
                }
                if (ci < line.clusterCount &&
                    clusters[ci].col == static_cast<uint32_t>(x)) {
                    const std::span<const uint32_t> cluster =
                        clusters[ci].entry.span();
                    for (size_t k = 1; k < cluster.size(); ++k) {
                        appendUtf8(*out, cluster[k]);
                    }
                }
            }
        }
        // Stored tail blanks were trimmed; padMissing restores them so a
        // soft-wrap seam inside the selection stays intact.
        for (int x = std::max(start, storedEnd); x < count; ++x) {
            appendUtf8(*out, ' ');
        }
        return;
    }
    const int gridY = absRow - historyCount;
    if (!c.screen || gridY < 0 || gridY >= c.rows) return;
    for (int x = std::max(0, fromCol); x < std::min(toCol, c.cols); ++x) {
        VTermScreenCell vc{};
        if (!vterm_screen_get_cell(c.screen, VTermPos{.row = gridY, .col = x},
                                   &vc)) {
            continue;
        }
        const Cell v = cellFromVTerm(vc);
        if (v.isWideRight() || v.width() == 0) continue;
        appendUtf8(*out, v.cp == 0 ? ' ' : v.cp);
        ClusterEntry extra;
        if (clusterFromVTerm(vc, &extra)) {
            const std::span<const uint32_t> cluster = extra.span();
            for (size_t k = 1; k < cluster.size(); ++k) {
                appendUtf8(*out, cluster[k]);
            }
        }
    }
}

void clampScroll(Core& c) {
    const int max = c.modes.altScreen ? 0 : static_cast<int>(c.history.size());
    c.scrollOffset = std::clamp(c.scrollOffset, 0, max);
}

void markRows(Core& c, int startRow, int endRow) {
    const int first = std::max(0, startRow);
    const int last = std::min(c.rows, endRow);
    for (int y = first; y < last; ++y) {
        c.rowDirty[static_cast<size_t>(y)] = 1;
    }
}

// Marks follow evicted history lines: a mark on an evicted line is silently
// dropped (it dies with its content), a surviving one re-anchors to the new
// absolute row. Shared by every path that shrinks the history prefix.
void evictCommandMarks(Core& c, int evicted) {
    if (evicted > 0 && !c.marks.empty()) {
        c.marks = marksAfterEviction(c.marks, evicted);
        ++c.generation;
    }
}

// Returns true when the interval still covers at least one cell.
bool hyperlinkValid(const Hyperlink& link) {
    return link.endRow > link.startRow ||
           (link.endRow == link.startRow && link.endCol > link.startCol);
}

// Hyperlink intervals follow the same text anchoring as command marks: the
// content they described moves down by the number of evicted history lines.
// An interval whose start was evicted keeps the surviving suffix (clamped to
// the first surviving row); an interval that lies entirely in the evicted
// prefix is dropped with its content. The open link's start follows too, so a
// link that spans the eviction boundary still closes correctly.
void evictHyperlinks(Core& c, int evicted) {
    if (evicted <= 0) return;
    if (c.openHyperlink.active) {
        if (c.openHyperlink.startRow < evicted) {
            c.openHyperlink.startRow = 0;
            c.openHyperlink.startCol = 0;
        } else {
            c.openHyperlink.startRow -= evicted;
        }
    }
    if (c.hyperlinks.empty()) return;

    std::vector<Hyperlink> kept;
    kept.reserve(c.hyperlinks.size());
    for (Hyperlink& link : c.hyperlinks) {
        if (link.endRow < evicted) continue;  // content evicted with the line
        if (link.startRow < evicted) {
            link.startRow = 0;
            link.startCol = 0;
        } else {
            link.startRow -= evicted;
        }
        link.endRow -= evicted;
        if (!hyperlinkValid(link)) continue;
        kept.push_back(std::move(link));
    }
    c.hyperlinks = std::move(kept);
}

// One call site for both kinds of row anchors. Every path that shrinks the
// history prefix must use this instead of evictCommandMarks() directly.
void evictAnchoredRows(Core& c, int evicted) {
    if (evicted <= 0) return;
    c.evictedLines += static_cast<uint64_t>(evicted);
    evictCommandMarks(c, evicted);
    evictHyperlinks(c, evicted);
}

// Drops the live grid's link intervals while keeping the ones in saved
// history. Used by full-screen erase/damage and alternate-screen switches,
// where the live cells are replaced but the scrollback still describes real
// content. An interval that straddles the boundary keeps its history part. An
// open link dies with the live extent it was measuring.
void trimHyperlinksToHistory(Core& c) {
    c.openHyperlink = OpenHyperlink{};
    const int history = static_cast<int>(c.history.size());
    std::vector<Hyperlink> kept;
    kept.reserve(c.hyperlinks.size());
    for (Hyperlink& link : c.hyperlinks) {
        if (link.startRow >= history) continue;  // entirely in the live grid
        if (link.endRow >= history) {
            if (history == 0) continue;
            link.endRow = history - 1;
            link.endCol = c.cols;
        }
        if (!hyperlinkValid(link)) continue;
        kept.push_back(std::move(link));
    }
    c.hyperlinks = std::move(kept);
}

void clearAllHyperlinks(Core& c) {
    c.hyperlinks.clear();
    releaseCapacity(c.hyperlinks);
    c.openHyperlink = OpenHyperlink{};
    releaseCapacity(c.openHyperlink.uri);
    c.hyperlinkLimitWarned = false;
}

void writeHistoryRun(HistoryLine& line, uint32_t index, uint32_t end,
                     const HistoryStyle& style) {
    const StyleRun run{.end = end, .style = style};
    std::memcpy(line.data.data() + historyRunOffset(line) +
                    static_cast<size_t>(index) * sizeof(StyleRun),
                &run, sizeof(run));
}

// Serializes one row pushed by libvterm into a compact history line. The
// passes over the row keep the buffer to one exact-sized allocation: one
// finds the trimmed end, one counts text bytes, runs, clusters and kinds,
// and the last writes them.
HistoryLine buildHistoryLine(Core& c, int cols, const VTermScreenCell* cells,
                             bool continuation) {
    HistoryLine line;
    line.continuation = continuation;
    if (cols <= 0) return line;

    int last = -1;
    for (int x = 0; x < cols; ++x) {
        const Cell cell = cellFromVTerm(cells[x]);
        ClusterEntry entry;
        const bool clustered = clusterFromVTerm(cells[x], &entry);
        // A lone combining mark on a blank base leaves a cell that isBlank()
        // considers empty; keep the column so the cluster is not trimmed.
        if (clustered || !isBlank(cell)) last = x;
    }
    if (last < 0) return line;

    line.cellCount = static_cast<uint32_t>(last + 1);
    HistoryStyle previous;
    bool haveRun = false;
    for (int x = 0; x <= last; ++x) {
        const Cell cell = cellFromVTerm(cells[x]);
        line.textBytes +=
            static_cast<uint32_t>(historyCodepointLength(cell.cp));
        if (historyKindForCell(cell) != kHistoryWidth1) line.hasKinds = true;
        const HistoryStyle style = historyStyleForCell(cell);
        if (!haveRun || !(style == previous)) {
            ++line.runCount;
            previous = style;
            haveRun = true;
        }
        ClusterEntry entry;
        if (clusterFromVTerm(cells[x], &entry)) ++line.clusterCount;
    }

    const size_t kindBytes =
        line.hasKinds
            ? (static_cast<size_t>(line.cellCount) * 2u + 7u) / 8u
            : 0u;
    const size_t needed = historyKindOffset(line) + kindBytes;
    line.data = takeHistoryBuffer(c, needed);
    line.data.resize(needed);
    std::fill(line.data.begin(), line.data.end(), uint8_t{0});

    size_t textPos = 0;
    uint32_t runIndex = 0;
    uint32_t clusterIndex = 0;
    HistoryStyle runStyle{};
    for (int x = 0; x <= last; ++x) {
        const Cell cell = cellFromVTerm(cells[x]);
        textPos += encodeHistoryCodepoint(line.data.data() + textPos, cell.cp);
        if (line.hasKinds) {
            setHistoryKind(line, static_cast<uint32_t>(x),
                           historyKindForCell(cell));
        }
        const HistoryStyle style = historyStyleForCell(cell);
        if (x == 0) {
            runStyle = style;
        } else if (!(style == runStyle)) {
            writeHistoryRun(line, runIndex++,
                            static_cast<uint32_t>(x), runStyle);
            runStyle = style;
        }
        ClusterEntry entry;
        if (clusterFromVTerm(cells[x], &entry)) {
            const HistoryCluster cluster{static_cast<uint32_t>(x), entry};
            std::memcpy(line.data.data() + historyClusterOffset(line) +
                            static_cast<size_t>(clusterIndex) *
                                sizeof(HistoryCluster),
                        &cluster, sizeof(cluster));
            ++clusterIndex;
        }
    }
    writeHistoryRun(line, runIndex++, line.cellCount, runStyle);
    return line;
}

void releaseHistoryLine(Core& c, HistoryLine&& line) {
    releaseHistoryBuffer(c, std::move(line.data));
}

void clearHistoryPool(Core& c) {
    c.linePool.clear();
    releaseCapacity(c.linePool);
    c.linePoolBytes = 0;
}

void clearHistoryStorage(Core& c) {
    while (!c.history.empty()) {
        releaseHistoryLine(c, std::move(c.history.front()));
        c.history.pop_front();
    }
    c.historyBytes = 0;
    clearHistoryPool(c);
}

void appendHistory(Core& c, HistoryLine&& line) {
    if (c.historyLimit == 0) {
        // Scrollback is disabled: the line is discarded, but the live grid
        // still scrolled it out, so anchors on the surviving content move up
        // one absolute row. History is empty here (setScrollbackLimit(0)
        // clears it), so this is exactly the eviction of the first row.
        releaseHistoryLine(c, std::move(line));
        c.graphics.releaseUnreferencedImages();
        if (c.reflowInProgress) {
            c.reflowEvictedLines += 1;
        } else {
            evictAnchoredRows(c, 1);
        }
        return;
    }
    const size_t bytes = historyLineBytes(line);
    if (bytes > c.historyLimit) {
        // A single line larger than the whole budget is discarded, but the
        // live grid still scrolled by one row: absolute anchors on the
        // surviving content move up exactly like the historyLimit == 0 path
        // above (and the row deserves an eviction count).
        releaseHistoryLine(c, std::move(line));
        c.graphics.releaseUnreferencedImages();
        if (c.reflowInProgress) {
            c.reflowEvictedLines += 1;
        } else {
            evictAnchoredRows(c, 1);
        }
        return;
    }

    int evicted = 0;
    while (!c.history.empty() && c.historyBytes + bytes > c.historyLimit) {
        c.historyBytes -= historyLineBytes(c.history.front());
        releaseHistoryLine(c, std::move(c.history.front()));
        c.history.pop_front();
        ++evicted;
    }
    c.history.push_back(std::move(line));
    c.historyBytes += bytes;

    // A new line shifts every live row's absolute row by one, so the side
    // cache's keys no longer describe the same cells.
    clearClusters(c);

    // Keep the viewport anchored to the same text: one new history line means
    // one more line above the live screen.
    if (c.scrollOffset > 0) ++c.scrollOffset;
    clampScroll(c);

    // Marks and links follow the same text-anchoring rule as scrollOffset
    // (see evictAnchoredRows). During a reflow the shift must wait until the
    // grid remap has run, since the remap's output is in the pre-eviction row
    // space.
    if (evicted > 0) {
        // Images never follow scrollback in v1, so any image without a live
        // placement is unreferenced once its lines have been evicted.
        c.graphics.releaseUnreferencedImages();
        if (c.reflowInProgress) {
            c.reflowEvictedLines += evicted;
        } else {
            evictAnchoredRows(c, evicted);
        }
    }
}

void onOutput(const char* s, size_t len, void* user) {
    auto& c = *static_cast<Core*>(user);
    if (len == 0 || !c.output) return;
    c.output(std::string_view(s, len));
}

int onDamage(VTermRect rect, void* user) {
    auto& c = *static_cast<Core*>(user);
    // A damage rect covering the whole grid means the live cells were
    // rewritten wholesale (ED 2, an alternate-screen switch, or libvterm's
    // full repaint after a mode change); the recorded live intervals no
    // longer describe the cells. A resize is excluded because resize()
    // remaps the intervals through the reflow map after this callback.
    if (!c.reflowInProgress && c.rows > 0 && c.cols > 0 &&
        rect.start_row <= 0 && rect.end_row >= c.rows &&
        rect.start_col <= 0 && rect.end_col >= c.cols) {
        trimHyperlinksToHistory(c);
    }
    markRows(c, rect.start_row, rect.end_row);
    ++c.generation;
    return 1;
}

int onMoveRect(VTermRect dest, VTermRect src, void* user) {
    auto& c = *static_cast<Core*>(user);
    markRows(c, dest.start_row, dest.end_row);
    markRows(c, src.start_row, src.end_row);
    return 1;
}

int onMoveCursor(VTermPos pos, VTermPos oldpos, int visible, void* user) {
    (void)visible;
    auto& c = *static_cast<Core*>(user);
    markRows(c, oldpos.row, oldpos.row + 1);
    markRows(c, pos.row, pos.row + 1);
    return 1;
}

int onSetTermProp(VTermProp prop, VTermValue* val, void* user) {
    auto& c = *static_cast<Core*>(user);
    if (!val) return 1;
    switch (prop) {
        case VTERM_PROP_CURSORVISIBLE:
            c.cursorVisible = val->boolean != 0;
            c.modes.cursorVisible = c.cursorVisible;
            ++c.generation;
            break;
        case VTERM_PROP_CURSORBLINK:
            c.cursorBlink = val->boolean != 0;
            c.modes.cursorBlink = c.cursorBlink;
            ++c.generation;
            break;
        case VTERM_PROP_CURSORSHAPE:
            c.modes.cursorShape = val->number;
            ++c.generation;
            break;
        case VTERM_PROP_ALTSCREEN:
            c.modes.altScreen = val->boolean != 0;
            // The kitty flag stack follows the buffer; modifyOtherKeys stays
            // terminal-wide and is unaffected.
            publishKeyProtocolModes(c);
            // No scrollback view of the alternate screen.
            c.scrollOffset = 0;
            // Placements belong to the buffer that created them.
            c.graphics.clearPlacements();
            // The other buffer's rows are not this buffer's rows. Links in
            // the saved primary history survive; the live grid's intervals
            // (including an open one) are discarded.
            trimHyperlinksToHistory(c);
            clearClusters(c);
            // libvterm does not emit per-row damage when the alt buffer is
            // entered, so force a full repaint.
            for (uint8_t& dirty : c.rowDirty) dirty = 1;
            ++c.generation;
            break;
        case VTERM_PROP_TITLE: {
            // Title strings arrive as initial/chunk/final fragments.
            if (val->string.initial) c.title.clear();
            if (val->string.str && val->string.len > 0) {
                c.title.append(val->string.str, val->string.len);
            }
            if (val->string.final) ++c.generation;
            break;
        }
        case VTERM_PROP_MOUSE:
            c.modes.mouseMode = val->number;
            break;
        case VTERM_PROP_FOCUSREPORT:
            c.modes.focusEvents = val->boolean != 0;
            break;
        default:
            // Icon name and dynamic colours are not consumed yet.
            break;
    }
    return 1;
}

int onBell(void* user) {
    auto& c = *static_cast<Core*>(user);
    ++c.bells;
    return 1;
}

int onResize(int /*rows*/, int /*cols*/, void* /*user*/) { return 1; }

int onSbPushLine4(int cols, const VTermScreenCell* cells, bool continuation,
                  void* user) {
    auto& c = *static_cast<Core*>(user);
    appendHistory(c, buildHistoryLine(c, cols, cells, continuation));
    return 1;
}

int onSbPopLine(int cols, VTermScreenCell* cells, void* user) {
    auto& c = *static_cast<Core*>(user);
    if (c.history.empty()) return 0;

    HistoryLine line = std::move(c.history.back());
    c.history.pop_back();
    c.historyBytes -= historyLineBytes(line);

    const HistoryCluster* clusters = historyClusters(line);
    uint32_t nextCluster = 0;
    HistoryCursor cursor(line);
    HistoryCell decoded;
    bool hasCell = cursor.next(&decoded);
    for (int x = 0; x < cols; ++x) {
        VTermScreenCell& out = cells[x];
        out = VTermScreenCell{};
        Cell src = blankCell();
        if (hasCell) {
            src = cellFromHistory(decoded.cp, decoded.kind, decoded.style);
        }

        if (src.flags & kCellWideRight) {
            out.chars[0] = static_cast<uint32_t>(-1);
            out.width = 1;
        } else {
            out.chars[0] = src.cp;
            out.width = static_cast<char>(src.width() >= 2 ? 2 : 1);
        }

        // Put the combining / ZWJ codepoints back so the reflowed grid keeps
        // the grapheme instead of silently flattening it to its base.
        const uint32_t column = static_cast<uint32_t>(x);
        while (nextCluster < line.clusterCount &&
               clusters[nextCluster].col < column) {
            ++nextCluster;
        }
        if (nextCluster < line.clusterCount &&
            clusters[nextCluster].col == column) {
            const ClusterEntry& entry = clusters[nextCluster].entry;
            for (size_t i = 1; i < entry.count; ++i) out.chars[i] = entry.cps[i];
            ++nextCluster;
        }

        out.attrs.bold = (src.flags & kCellBold) ? 1 : 0;
        out.attrs.italic = (src.flags & kCellItalic) ? 1 : 0;
        out.attrs.underline = (src.flags & kCellUnderline)
                                  ? VTERM_UNDERLINE_SINGLE
                                  : VTERM_UNDERLINE_OFF;
        out.attrs.blink = (src.flags & kCellBlink) ? 1 : 0;
        out.attrs.reverse = (src.flags & kCellReverse) ? 1 : 0;
        out.attrs.strike = (src.flags & kCellStrike) ? 1 : 0;
        out.attrs.conceal = (src.flags & kCellDim) ? 1 : 0;
        out.fg = toVTermColor(src.fg);
        out.bg = toVTermColor(src.bg);
        if (hasCell) hasCell = cursor.next(&decoded);
    }

    releaseHistoryLine(c, std::move(line));
    clearClusters(c);
    if (c.scrollOffset > 0) --c.scrollOffset;
    clampScroll(c);
    return 1;
}

int onSbClear(void* user) {
    auto& c = *static_cast<Core*>(user);
    // CSI 3J erases the saved lines: marks anchored in history vanish with
    // their content, grid marks re-anchor onto the live rows -- exactly the
    // eviction of the whole history prefix.
    const int evicted = static_cast<int>(c.history.size());
    clearHistoryStorage(c);
    releaseCapacity(c.history);
    c.scrollOffset = 0;
    clearClusters(c);
    releaseCapacity(c.clusters);
    c.graphics.releaseUnreferencedImages();
    evictAnchoredRows(c, evicted);
    shrinkCapacity(c.marks);
    shrinkCapacity(c.hyperlinks);
    return 1;
}

const VTermScreenCallbacks kScreenCallbacks = {
    .damage = &onDamage,
    .moverect = &onMoveRect,
    .movecursor = &onMoveCursor,
    .settermprop = &onSetTermProp,
    .bell = &onBell,
    .resize = &onResize,
    .sb_pushline = nullptr,
    .sb_popline = &onSbPopLine,
    .sb_clear = &onSbClear,
    .sb_pushline4 = &onSbPushLine4,
};

// DCS/APC strings the state layer does not recognise reach these fallbacks.
// Each fragment refreshes the cursor cell first: a placement belongs where the
// cursor was when the string terminated.
int onGraphicsDcs(const char* command, size_t commandlen,
                  VTermStringFragment frag, void* user) {
    auto& c = *static_cast<Core*>(user);
    VTermPos pos{};
    if (c.state) vterm_state_get_cursorpos(c.state, &pos);
    c.graphics.setCursor(pos.col, pos.row);
    const GraphicStringFragment payload{frag.str, frag.len, frag.initial,
                                        frag.final};
    c.graphics.feedDcs(
        command && commandlen > 0 ? std::string_view(command, commandlen)
                                  : std::string_view{},
        payload);
    return 1;
}

int onGraphicsApc(VTermStringFragment frag, void* user) {
    auto& c = *static_cast<Core*>(user);
    VTermPos pos{};
    if (c.state) vterm_state_get_cursorpos(c.state, &pos);
    c.graphics.setCursor(pos.col, pos.row);
    c.graphics.feedApc(
        frag.str && frag.len > 0 ? std::string_view(frag.str, frag.len)
                                 : std::string_view{},
        frag.initial, frag.final);
    return 1;
}

// OSC commands the state layer does not recognise (anything but 0/1/2/52)
// reach this hook; command 133 is the shell-integration channel. Payloads
// arrive in fragments -- an initial one, any number of continuation pieces,
// then the final one carrying ST/BEL -- and are matched only once the whole
// payload is in. An OSC aborted by a stray ESC never produces a final
// fragment; the next sequence's initial fragment discards the stale bytes.
constexpr int kOscShellIntegration = 133;
// Desktop-notification channels. Both reach the fallback: libvterm owns only
// OSC 0/1/2/52.
constexpr int kOscNotification = 9;
constexpr int kOscNotification777 = 777;
// A legitimate 133 payload (event letter, optional exit code, optional
// FinalTerm-style parameters) is a few dozen bytes; the cap only bounds a
// hostile stream that never terminates.
constexpr size_t kMaxOsc133Payload = 4096;

// Classifies one complete 133 payload. "133;D" with no argument means
// success; D exit codes must be plain digits (saturated at INT_MAX), A/B/C
// tolerate FinalTerm-style ";cl=m" parameter lists. Everything else --
// unknown final letter, non-digit codes, junk after the event letter -- is
// rejected so a malformed sequence cannot fabricate a mark.
struct Osc133Event {
    MarkEvent event = MarkEvent::PromptStart;
    int exitCode = 0;
};

std::optional<Osc133Event> parseOsc133(std::string_view payload) {
    if (payload.empty()) return std::nullopt;
    Osc133Event out;
    switch (payload[0]) {
        case 'A': out.event = MarkEvent::PromptStart; break;
        case 'B': out.event = MarkEvent::PromptEnd; break;
        case 'C': out.event = MarkEvent::CommandStart; break;
        case 'D': out.event = MarkEvent::CommandDone; break;
        default: return std::nullopt;
    }
    const std::string_view rest = payload.substr(1);
    if (out.event != MarkEvent::CommandDone) {
        if (!rest.empty() && rest[0] != ';') return std::nullopt;
        return out;
    }
    if (rest.empty()) return out;
    if (rest[0] != ';') return std::nullopt;

    std::string_view field = rest.substr(1);
    if (const size_t next = field.find(';'); next != std::string_view::npos) {
        field = field.substr(0, next);
    }
    if (field.empty()) return out;

    constexpr int kMaxExitCode = std::numeric_limits<int>::max();
    int code = 0;
    for (const char ch : field) {
        if (ch < '0' || ch > '9') return std::nullopt;
        const int digit = ch - '0';
        if (code > (kMaxExitCode - digit) / 10) {
            code = kMaxExitCode;
        } else {
            code = code * 10 + digit;
        }
    }
    out.exitCode = code;
    return out;
}

void recordMark(Core& c, MarkEvent event, int exitCode) {
    // The mark anchors where the cursor stands when the sequence terminates:
    // absolute row = history lines + live-grid row (the alt screen has no
    // history of its own, so its rows land in the same space). The column
    // rides along for the hover preview: on B it is the first cell of the
    // typed input, on C the cursor position that ends it.
    VTermPos pos{};
    if (c.state) vterm_state_get_cursorpos(c.state, &pos);
    CommandMark mark;
    mark.row = static_cast<int>(c.history.size()) + pos.row;
    mark.col = pos.col;
    mark.event = event;
    mark.exitCode = exitCode;
    c.marks.push_back(mark);
    ++c.generation;
}

// OSC 7 working-directory reporting ------------------------------------------
//
// Shell hooks emit `ESC ] 7 ; file://HOST/PATH ST` after every prompt. Only the
// path is used: the host names the machine the shell runs on and is ignored (a
// remote shell reports its own hostname, while the terminal that will start the
// next tab lives on this one). The path is percent-decoded, so spaces and
// non-ASCII bytes survive a shell hook that encodes them.
//
// A payload is rejected as a whole -- leaving the previous directory in place
// -- when it is not a file URL, carries no absolute path, percent-decodes to
// something malformed, or names a path over the size cap. The cap matches the
// shell-integration convention of 4096 bytes for the decoded path.
constexpr int kOscWorkingDirectory = 7;
constexpr size_t kMaxOsc7PathBytes = 4096;
// Three encoded bytes per path byte, plus the scheme and authority prefix.
constexpr size_t kMaxOsc7PayloadBytes = 3 * kMaxOsc7PathBytes + 64;
constexpr std::string_view kOsc7Scheme = "file:";

int hexValue(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

// Scheme comparison is ASCII case-insensitive, per RFC 3986.
bool hasFileScheme(std::string_view payload) {
    if (payload.size() < kOsc7Scheme.size()) return false;
    for (size_t i = 0; i < kOsc7Scheme.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(payload[i])) !=
            kOsc7Scheme[i]) {
            return false;
        }
    }
    return true;
}

// Percent-decoding. Returns nullopt on a stray '%' or a non-hex pair: a path
// the shell did not encode correctly is more likely garbage than a real name.
std::optional<std::string> percentDecode(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '%') {
            out.push_back(text[i]);
            continue;
        }
        if (i + 2 >= text.size()) return std::nullopt;
        const int high = hexValue(text[i + 1]);
        const int low = hexValue(text[i + 2]);
        if (high < 0 || low < 0) return std::nullopt;
        out.push_back(static_cast<char>((high << 4) | low));
        i += 2;
    }
    return out;
}

// Classifies one complete OSC 7 payload. "file://HOST/PATH": the authority is
// skipped, the path must start with '/'. Control bytes never reach a directory
// name, so they mean the payload is not a real report.
std::optional<std::string> parseOsc7Payload(std::string_view payload) {
    if (!hasFileScheme(payload)) return std::nullopt;
    std::string_view rest = payload.substr(kOsc7Scheme.size());
    // The two slashes introduce the authority; `file:/path` and `file:path`
    // are outside the shell-integration form and are not guessed at.
    if (!rest.starts_with("//")) return std::nullopt;
    rest.remove_prefix(2);
    const size_t slash = rest.find('/');
    if (slash == std::string_view::npos) return std::nullopt;

    std::optional<std::string> decoded = percentDecode(rest.substr(slash));
    if (!decoded) return std::nullopt;
    if (decoded->empty() || decoded->front() != '/') return std::nullopt;
    if (decoded->size() > kMaxOsc7PathBytes) return std::nullopt;
    for (const char ch : *decoded) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        if (byte < 0x20 || byte == 0x7f) return std::nullopt;
    }
    return decoded;
}

// OSC 8 hyperlink recording ------------------------------------------------
//
// libvterm would hand OSC 8 to the unrecognised-OSC fallback, but a link needs
// the cursor position on both sides of the sequence (the opening position and
// the closing position), not just at one fragment. The feed path therefore
// splits the byte stream around OSC 8: it feeds the text before the sequence,
// reads the cursor, parses the sequence itself, then feeds the text after it.
// The sequence never reaches libvterm. Only a genuine "ESC ] 8 ;" prefix takes
// this path; every other byte is still fed in bulk.

VTermPos currentCursor(const Core& c) {
    VTermPos pos{};
    if (c.state) vterm_state_get_cursorpos(c.state, &pos);
    return pos;
}

bool cursorCellHasContent(const Core& c, VTermPos pos) {
    if (!c.screen) return false;
    VTermScreenCell cell{};
    return vterm_screen_get_cell(c.screen, pos, &cell) && cell.chars[0] != 0;
}

// Opening position of a link. A cursor parked on the last column after
// writing a cell is waiting for the next glyph to wrap, so that glyph goes to
// the next row; recording the pending column would make the link claim the
// previous text's cell.
void linkStartPosition(const Core& c, int* row, int* col) {
    const VTermPos pos = currentCursor(c);
    *row = static_cast<int>(c.history.size()) + pos.row;
    *col = pos.col;
    if (c.cols > 0 && pos.col == c.cols - 1 && cursorCellHasContent(c, pos)) {
        *row += 1;
        *col = 0;
    }
}

// Closing position, exclusive. A cursor on the last column after writing the
// final cell still reports that column (libvterm's wrap-pending state), so
// include it. A cursor at column 0 of a soft-wrapped row means the link ended
// at the right edge of the previous row.
void linkEndPosition(const Core& c, int* row, int* col) {
    const VTermPos pos = currentCursor(c);
    *row = static_cast<int>(c.history.size()) + pos.row;
    *col = pos.col;
    if (pos.col == 0 && *row > c.openHyperlink.startRow) {
        const VTermLineInfo* info =
            c.state ? vterm_state_get_lineinfo(c.state, pos.row) : nullptr;
        if (info && info->continuation) {
            *row -= 1;
            *col = c.cols;
            return;
        }
    }
    if (c.cols > 0 && pos.col == c.cols - 1 &&
        cursorCellHasContent(c, pos)) {
        *col = c.cols;
    }
}

void closeOpenHyperlink(Core& c, int endRow, int endCol) {
    if (!c.openHyperlink.active) return;
    OpenHyperlink open = std::move(c.openHyperlink);
    c.openHyperlink = OpenHyperlink{};

    if (endRow < open.startRow ||
        (endRow == open.startRow && endCol <= open.startCol)) {
        return;  // no text landed inside the link
    }
    if (c.hyperlinks.size() >= kMaxHyperlinks) {
        if (!c.hyperlinkLimitWarned) {
            c.hyperlinkLimitWarned = true;
            logDebug("osc8: hyperlink dropped, at most {} links are tracked",
                     kMaxHyperlinks);
        }
        return;
    }
    c.hyperlinkLimitWarned = false;
    c.hyperlinks.push_back(Hyperlink{
        .startRow = open.startRow,
        .startCol = open.startCol,
        .endRow = endRow,
        .endCol = endCol,
        .uri = std::move(open.uri),
    });
}

void closeOpenHyperlinkAtCursor(Core& c) {
    if (!c.openHyperlink.active) return;
    int row = 0;
    int col = 0;
    linkEndPosition(c, &row, &col);
    closeOpenHyperlink(c, row, col);
}

// Applies one complete, terminated OSC 8 payload. A malformed payload leaves
// the current link untouched; a new open always ends the previous link at the
// cursor, even when the new URI is rejected or too long, so a hostile link
// cannot extend an earlier one.
void applyOsc8Payload(Core& c, std::string_view payload) {
    const std::optional<Osc8Payload> parsed = parseOsc8Payload(payload);
    if (!parsed) return;

    int row = 0;
    int col = 0;
    linkStartPosition(c, &row, &col);
    closeOpenHyperlinkAtCursor(c);

    if (parsed->uri.empty()) return;  // OSC 8 ;; is the close form
    if (parsed->uri.size() > kMaxHyperlinkUriBytes) {
        if (!c.hyperlinkLimitWarned) {
            c.hyperlinkLimitWarned = true;
            logDebug("osc8: hyperlink dropped, URI exceeds {} bytes",
                     kMaxHyperlinkUriBytes);
        }
        return;
    }
    if (!isOpenableHyperlinkUri(parsed->uri)) return;  // plain text
    c.openHyperlink.active = true;
    c.openHyperlink.startRow = row;
    c.openHyperlink.startCol = col;
    c.openHyperlink.uri = parsed->uri;
}

constexpr std::string_view kOsc8Prefix = "\x1b]8;";

enum class Osc8ScanKind {
    Terminated,  // BEL or ST found
    Aborted,     // CAN/SUB or a non-ST ESC ended the string without BEL/ST
    Incomplete,  // the buffer ends inside the payload (or after ESC)
};

struct Osc8Scan {
    Osc8ScanKind kind = Osc8ScanKind::Incomplete;
    size_t payloadEnd = 0;
    size_t next = 0;  // first byte after the sequence (or the aborting ESC)
};

// Finds the terminator of an OSC 8 payload starting at `from`. The C1 ST byte
// is not recognized because libvterm runs in UTF-8 mode, where 0x9c is a
// continuation byte rather than a control.
Osc8Scan scanOsc8Payload(std::string_view bytes, size_t from) {
    for (size_t i = from; i < bytes.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(bytes[i]);
        if (ch == 0x07) {  // BEL
            return Osc8Scan{Osc8ScanKind::Terminated, i, i + 1};
        }
        if (ch == 0x18 || ch == 0x1a) {  // CAN / SUB
            return Osc8Scan{Osc8ScanKind::Aborted, i, i + 1};
        }
        if (ch == 0x1b) {
            if (i + 1 >= bytes.size()) return Osc8Scan{};
            if (bytes[i + 1] == '\\') {  // ST
                return Osc8Scan{Osc8ScanKind::Terminated, i, i + 2};
            }
            // A non-ST ESC aborts the string and starts the next sequence.
            return Osc8Scan{Osc8ScanKind::Aborted, i, i};
        }
    }
    return Osc8Scan{};
}

void feedSegment(Core& c, std::string_view bytes) {
    if (!c.vt || bytes.empty()) return;
    vterm_input_write(c.vt, bytes.data(), bytes.size());
}

// The kitty keyboard protocol and xterm's modifyOtherKeys share a family of
// private CSI sequences:
//   CSI > flags u         push a flags entry
//   CSI < n u             pop n entries (default 1)
//   CSI = flags ; mode u  replace / OR / AND-NOT the current entry
//   CSI ? u               query the current flags
//   CSI > 4 ; n m         set the modifyOtherKeys level
//
// libvterm's state layer routes only '>' and '?' leaders to its unrecognised
// CSI fallback; '<' and '=' are rejected before the fallback is reached, so
// the whole family has to be recognised on the feed path. The forms the
// fallback can see are fed back into the stream in order so it stays the
// parser for those, while pop and set are applied here. Everything that is
// not one of these sequences is fed through untouched.
enum class KittyCsiKind { NotKitty, Incomplete, Complete };

struct KittyCsi {
    KittyCsiKind kind = KittyCsiKind::NotKitty;
    char leader = 0;
    char command = 0;
    std::array<long, 2> args{-1, -1};
    int argCount = 0;
    size_t next = 0;  // first byte after the sequence when Complete
    // '<' and '=' never reach the fallback, so feedSequences() applies them.
    bool handledHere = false;
};

// Parses one private CSI at `start`, where bytes[start] is ESC and
// bytes[start + 1] is '['. A parameter list cut off by the end of the buffer
// is Incomplete only when the leader still allows one of the sequences above;
// a '?' form with parameters already belongs to libvterm (DECSET and friends).
KittyCsi scanKittyCsi(std::string_view bytes, size_t start) {
    KittyCsi out;
    size_t i = start + 2;
    if (i >= bytes.size()) {
        // The leader has not arrived yet, so it may still be one of ours.
        out.kind = KittyCsiKind::Incomplete;
        return out;
    }
    const char leader = bytes[i];
    if (leader != '<' && leader != '=' && leader != '>' && leader != '?') {
        return out;
    }
    out.leader = leader;
    ++i;

    long value = -1;
    bool haveValue = false;
    while (i < bytes.size()) {
        const char ch = bytes[i];
        if (i - start > kMaxKittyCsiLength) {
            // No protocol sequence is this long; stop carrying it and let
            // libvterm see the bytes instead.
            return out;
        }
        if (ch >= '0' && ch <= '9') {
            if (!haveValue) {
                value = 0;
                haveValue = true;
            }
            // Saturating is enough: flags are bit masks and counts are
            // clamped to the stack depth.
            if (value < 100000000L) value = value * 10 + (ch - '0');
            ++i;
            continue;
        }
        if (ch == ';') {
            if (out.argCount < static_cast<int>(out.args.size())) {
                out.args[static_cast<size_t>(out.argCount)] = value;
            }
            ++out.argCount;
            value = -1;
            haveValue = false;
            ++i;
            continue;
        }
        break;
    }
    if (i >= bytes.size()) {
        // '?' only has the parameterless query form, so a parameter already
        // means libvterm owns the sequence and can continue it itself. The
        // other leaders have no form libvterm can route, so their partial
        // sequences have to stay here until the command byte arrives.
        if (leader != '?' || (out.argCount == 0 && !haveValue)) {
            out.kind = KittyCsiKind::Incomplete;
        }
        return out;
    }
    if (haveValue) {
        if (out.argCount < static_cast<int>(out.args.size())) {
            out.args[static_cast<size_t>(out.argCount)] = value;
        }
        ++out.argCount;
    }

    const char command = bytes[i];
    if (command < 0x40 || command > 0x7e) return out;  // not a CSI final byte
    out.command = command;
    out.next = i + 1;

    bool kitty = false;
    if (command == 'u') {
        kitty = leader == '?' ? out.argCount == 0 : true;
    } else if (command == 'm' && leader == '>') {
        kitty = out.argCount >= 1 && out.args[0] == 4;
    }
    if (!kitty) return out;

    out.kind = KittyCsiKind::Complete;
    out.handledHere = leader == '<' || leader == '=';
    return out;
}

// CSI < n u and CSI = flags ; mode u, the two forms libvterm's state layer
// never hands to the fallback.
void applyLocalKittyCsi(Core& c, const KittyCsi& seq) {
    KittyKeyStack& stack = activeKittyStack(c);
    if (seq.leader == '<') {
        const long requested = seq.args[0] < 0 ? 1 : seq.args[0];
        const long count =
            std::clamp<long>(requested, 1, static_cast<long>(kKittyStackDepth));
        stack.pop(static_cast<size_t>(count));
    } else {
        const long flags = std::clamp<long>(seq.args[0], 0, 0xff);
        // Invalid modes must leave the current entry alone; only 1/2/3 change
        // it (see KittyKeyStack::set). Clamping a typo like 4 to 3 would
        // silently clear bits instead.
        const long mode = seq.args[1] < 0 ? 1 : seq.args[1];
        stack.set(static_cast<uint8_t>(flags), static_cast<int>(mode));
    }
    publishKeyProtocolModes(c);
}

// Splits one feed around OSC 8 sequences and kitty keyboard sequences; see
// the block comments above each scanner. `osc8Pending`/`kittyPending` carry a
// partial sequence into the next call, which is what makes a sequence split
// across writes work.
void feedSequences(Core& c, std::string_view bytes) {
    std::string combined;
    std::string_view data = bytes;
    if (!c.osc8Pending.empty() || !c.kittyPending.empty()) {
        combined = std::move(c.osc8Pending);
        c.osc8Pending.clear();
        combined += c.kittyPending;
        c.kittyPending.clear();
        combined.append(bytes);
        data = combined;
    }

    size_t segmentStart = 0;
    size_t pos = 0;
    while (pos < data.size()) {
        if (c.osc8Discarding) {
            const Osc8Scan scan = scanOsc8Payload(data, pos);
            if (scan.kind == Osc8ScanKind::Incomplete) return;  // drop the rest
            c.osc8Discarding = false;
            segmentStart = scan.next;
            pos = scan.next;
            continue;
        }

        const size_t esc = data.find('\x1b', pos);
        if (esc == std::string_view::npos) break;

        if (esc + 1 < data.size() && data[esc + 1] == '[') {
            const KittyCsi csi = scanKittyCsi(data, esc);
            if (csi.kind == KittyCsiKind::Incomplete) {
                feedSegment(c, data.substr(segmentStart, esc - segmentStart));
                c.kittyPending.assign(data.substr(esc));
                return;
            }
            if (csi.kind == KittyCsiKind::Complete) {
                feedSegment(c, data.substr(segmentStart, esc - segmentStart));
                if (csi.handledHere) {
                    applyLocalKittyCsi(c, csi);
                } else {
                    // Push, query and modifyOtherKeys go through libvterm so
                    // its CSI fallback sees them in stream order.
                    feedSegment(c, data.substr(esc, csi.next - esc));
                }
                segmentStart = csi.next;
                pos = csi.next;
                continue;
            }
        }

        size_t matched = 0;
        while (matched < kOsc8Prefix.size() && esc + matched < data.size() &&
               data[esc + matched] == kOsc8Prefix[matched]) {
            ++matched;
        }
        if (matched == kOsc8Prefix.size()) {
            feedSegment(c, data.substr(segmentStart, esc - segmentStart));
            const size_t payloadStart = esc + kOsc8Prefix.size();
            const Osc8Scan scan = scanOsc8Payload(data, payloadStart);
            if (scan.kind == Osc8ScanKind::Incomplete) {
                if (data.size() - payloadStart > kMaxOsc8PayloadBytes) {
                    c.osc8Discarding = true;
                    // Keep a trailing ESC: it may be the first half of an ST
                    // split across the feed boundary. The discard scan below
                    // handles it without storing the rest of the payload.
                    if (data.back() == '\x1b') c.osc8Pending.push_back('\x1b');
                    logDebug(
                        "osc8: hyperlink dropped, payload exceeds {} bytes",
                        kMaxOsc8PayloadBytes);
                    return;
                }
                c.osc8Pending.assign(data.substr(esc));
                return;
            }
            if (scan.kind == Osc8ScanKind::Terminated) {
                applyOsc8Payload(
                    c, data.substr(payloadStart, scan.payloadEnd - payloadStart));
            }
            // An aborted payload changes no link state; the ESC that aborted
            // it is rescanned as the start of the next sequence.
            segmentStart = scan.next;
            pos = scan.next;
            continue;
        }
        if (matched == data.size() - esc) {
            // A possible prefix cut off by the end of this feed.
            feedSegment(c, data.substr(segmentStart, esc - segmentStart));
            c.osc8Pending.assign(data.substr(esc));
            return;
        }
        pos = esc + 1;
    }
    feedSegment(c, data.substr(segmentStart));
}

// Appends one notification, dropping the oldest when the queue is full. The
// content is never logged; only the queue bound keeps a spamming program from
// growing memory.
void pushNotification(Core& c, VTermEngine::Notification note) {
    if (c.notifications.size() >= kMaxNotifications) {
        c.notifications.pop_front();
    }
    c.notifications.push_back(std::move(note));
}

int onOscFallback(int command, VTermStringFragment frag, void* user) {
    auto& c = *static_cast<Core*>(user);
    if (command == kOscWorkingDirectory) {
        if (frag.initial) {
            c.osc7.clear();
            c.osc7Overflow = false;
        }
        if (frag.str && frag.len > 0 && !c.osc7Overflow) {
            if (frag.len <= kMaxOsc7PayloadBytes &&
                c.osc7.size() + frag.len <= kMaxOsc7PayloadBytes) {
                c.osc7.append(frag.str, frag.len);
            } else {
                c.osc7Overflow = true;
            }
        }
        if (!frag.final) return 1;

        // A rejected payload leaves the previous directory untouched.
        if (!c.osc7Overflow) {
            if (std::optional<std::string> path = parseOsc7Payload(c.osc7)) {
                c.workingDirectory = std::move(*path);
            }
        }
        c.osc7.clear();
        c.osc7Overflow = false;
        return 1;
    }
    if (command == kOscNotification || command == kOscNotification777) {
        if (frag.initial) {
            c.notification.begin(command == kOscNotification777);
        }
        if (frag.str && frag.len > 0) {
            c.notification.append(std::string_view(frag.str, frag.len));
        }
        if (!frag.final) return 1;

        if (std::optional<VTermEngine::Notification> note =
                c.notification.finish()) {
            pushNotification(c, std::move(*note));
        }
        c.notification.reset();
        return 1;
    }
    if (command != kOscShellIntegration) return 0;
    if (frag.initial) {
        c.osc133.clear();
        c.osc133Overflow = false;
    }
    if (frag.str && frag.len > 0 && !c.osc133Overflow) {
        if (frag.len <= kMaxOsc133Payload &&
            c.osc133.size() + frag.len <= kMaxOsc133Payload) {
            c.osc133.append(frag.str, frag.len);
        } else {
            c.osc133Overflow = true;
        }
    }
    if (!frag.final) return 1;

    if (!c.osc133Overflow) {
        if (const std::optional<Osc133Event> event = parseOsc133(c.osc133)) {
            recordMark(c, event->event, event->exitCode);
        }
    }
    c.osc133.clear();
    c.osc133Overflow = false;
    return 1;
}

// The screen-level unrecognised-fallbacks table; libvterm forwards it to the
// state layer. OSC carries the shell-integration hook, DCS/APC the graphics
// decoders, CSI the kitty keyboard push/query/modifyOtherKeys forms. The
// '<'/'=' forms are handled on the feed path because the state layer rejects
// those leaders before consulting this table.
int onCsiFallback(const char* leader, const long args[], int argcount,
                  const char* intermed, char command, void* user) {
    if (!leader || leader[0] == '\0' || leader[1] != '\0') return 0;
    if (intermed && intermed[0] != '\0') return 0;

    auto& c = *static_cast<Core*>(user);
    const auto arg = [argcount, args](int index) -> long {
        if (index >= argcount) return -1;
        return CSI_ARG_IS_MISSING(args[index])
                   ? -1
                   : static_cast<long>(CSI_ARG(args[index]));
    };

    if (leader[0] == '?' && command == 'u' && argcount <= 1 && arg(0) < 0) {
        const uint8_t flags =
            activeKittyStack(c).current() & kKittyDisambiguateEscapeCodes;
        emitSequence(c, flags ? "\x1b[?1u" : "\x1b[?0u");
        return 1;
    }
    if (leader[0] == '>' && command == 'u') {
        activeKittyStack(c).push(
            static_cast<uint8_t>(std::clamp<long>(arg(0), 0, 0xff)));
        publishKeyProtocolModes(c);
        return 1;
    }
    if (leader[0] == '>' && command == 'm' && arg(0) == 4) {
        // Only level 2 changes the encoding; 0, 1 and the unsupported level 3
        // leave the traditional layer in charge.
        c.modifyOtherKeys =
            static_cast<int>(std::clamp<long>(arg(1), 0, 3));
        publishKeyProtocolModes(c);
        return 1;
    }
    return 0;
}

const VTermStateFallbacks kUnrecognisedFallbacks = {
    .control = nullptr,
    .csi = &onCsiFallback,
    .osc = &onOscFallback,
    .dcs = &onGraphicsDcs,
    .apc = &onGraphicsApc,
    .pm = nullptr,
    .sos = nullptr,
};

// OSC 52: libvterm decodes the base64 before calling `set`, so the fragments
// here are plain bytes. A single transfer is capped at 1 MiB; the content is
// never logged, only the fact that a transfer was dropped.
constexpr size_t kMaxOsc52Bytes = 1024u * 1024u;

// `c` is the clipboard; a lone `p`/`q` is the primary selection. Any
// combination of target bits only touches the clipboard, matching the spec's
// "multiple targets serve the clipboard" rule. `s` and the cut buffers have no
// SDL equivalent, so they take the clipboard too.
VTermEngine::ClipboardTarget clipboardTargetFor(VTermSelectionMask mask) {
    const unsigned bits = static_cast<unsigned>(mask);
    if (bits == VTERM_SELECTION_PRIMARY || bits == VTERM_SELECTION_SECONDARY) {
        return VTermEngine::ClipboardTarget::Primary;
    }
    return VTermEngine::ClipboardTarget::Clipboard;
}

// vterm_state_send_selection picks the reply letter from the c/p/q/s bits; a
// mask with only `s` or a cut-buffer bit would index past that table, so those
// queries are answered as clipboard queries.
VTermSelectionMask selectionReplyMask(VTermSelectionMask mask) {
    const unsigned known = mask & (VTERM_SELECTION_CLIPBOARD |
                                   VTERM_SELECTION_PRIMARY |
                                   VTERM_SELECTION_SECONDARY);
    if (!known) return VTERM_SELECTION_CLIPBOARD;
    return static_cast<VTermSelectionMask>(known);
}

int onSelectionSet(VTermSelectionMask mask, VTermStringFragment frag,
                   void* user) {
    auto& c = *static_cast<Core*>(user);
    if (frag.initial) {
        c.osc52Payload.clear();
        releaseCapacity(c.osc52Payload);
        c.osc52Overflow = false;
    }
    if (frag.str && frag.len > 0 && !c.osc52Overflow) {
        if (frag.len > kMaxOsc52Bytes ||
            c.osc52Payload.size() + frag.len > kMaxOsc52Bytes) {
            c.osc52Overflow = true;
            c.osc52Payload.clear();
            releaseCapacity(c.osc52Payload);
        } else {
            c.osc52Payload.append(frag.str, frag.len);
        }
    }
    if (!frag.final) return 1;

    if (c.osc52Overflow) {
        logDebug("osc52: clipboard write dropped, payload exceeds {} bytes",
                 kMaxOsc52Bytes);
        c.osc52Payload.clear();
        releaseCapacity(c.osc52Payload);
        c.osc52Overflow = false;
        return 1;
    }
    std::string payload;
    payload.swap(c.osc52Payload);

    if (c.osc52Mode == Osc52Mode::Off) {
        logDebug("osc52: clipboard write rejected, osc52 = off");
        return 1;
    }
    if (!c.clipboardWrite) {
        logDebug("osc52: clipboard write dropped, no hook ({} bytes)",
                 payload.size());
        return 1;
    }
    c.clipboardWrite(clipboardTargetFor(mask), payload);
    return 1;
}

int onSelectionQuery(VTermSelectionMask mask, void* user) {
    auto& c = *static_cast<Core*>(user);
    std::string text;
    if (c.osc52Mode == Osc52Mode::ReadWrite && c.clipboardRead) {
        text = c.clipboardRead(clipboardTargetFor(mask));
        if (text.size() > kMaxOsc52Bytes) {
            logDebug("osc52: clipboard read dropped, payload exceeds {} bytes",
                     kMaxOsc52Bytes);
            text.clear();
        }
    }
    // Off/Write, a missing hook and an oversized read all answer with an empty
    // payload: the querying application must always get a reply.
    if (!c.state) return 1;
    const VTermStringFragment reply{
        .str = text.empty() ? nullptr : text.data(),
        .len = text.size(),
        .initial = true,
        .final = true,
    };
    vterm_state_send_selection(c.state, selectionReplyMask(mask), reply);
    return 1;
}

// The state-level selection table: libvterm owns OSC 52 parsing and base64
// decoding, this engine owns the policy, the hooks and the size cap.
const VTermSelectionCallbacks kSelectionCallbacks = {
    .set = &onSelectionSet,
    .query = &onSelectionQuery,
};

VTermModifier toVTermMods(uint16_t sdlMod) {
    int mods = VTERM_MOD_NONE;
    if (sdlMod & SDL_KMOD_SHIFT) mods |= VTERM_MOD_SHIFT;
    if (sdlMod & SDL_KMOD_ALT) mods |= VTERM_MOD_ALT;
    if (sdlMod & SDL_KMOD_CTRL) mods |= VTERM_MOD_CTRL;
    return static_cast<VTermModifier>(mods);
}

// Ctrl combinations that stock shells expect as traditional control bytes
// instead of the CSI u encoding libvterm emits for them. Matched by the
// unshifted keycode, so Ctrl+_ or Ctrl+? (Shift+Minus/Slash on a US layout)
// still hit the same key; `shift` only picks between the two forms of Slash
// and enables the Ctrl+_ byte.
std::optional<uint8_t> legacyControlByte(uint32_t keycode, bool shift) {
    if (keycode >= 'A' && keycode <= 'Z') keycode += 0x20;
    switch (keycode) {
        case SDLK_I: return 0x09;  // Tab
        case SDLK_J: return 0x0A;  // LF
        case SDLK_M: return 0x0D;  // CR
        case SDLK_2: return 0x00;  // Ctrl+@
        case SDLK_4: return 0x1C;  // Ctrl+backslash
        case SDLK_6: return 0x1E;  // Ctrl+^
        case SDLK_LEFTBRACKET: return 0x1B;  // ESC
        case SDLK_RIGHTBRACKET: return 0x1D;
        case SDLK_BACKSLASH: return 0x1C;
        case SDLK_SLASH: return shift ? 0x7F : 0x1F;  // Ctrl+? / Ctrl+/
        case SDLK_MINUS:
            if (shift) return 0x1F;  // Ctrl+_ (undo)
            return std::nullopt;
        case SDLK_BACKSPACE: return 0x08;  // xterm's Ctrl+Backspace
        case SDLK_RETURN:
        case SDLK_KP_ENTER: return 0x0D;
        case SDLK_SPACE: return 0x00;
        default: return std::nullopt;
    }
}

VTermKey mapSpecialKey(uint32_t keycode) {
    switch (keycode) {
        case SDLK_RETURN:
        case SDLK_RETURN2:
            return VTERM_KEY_ENTER;
        case SDLK_KP_ENTER:
            return VTERM_KEY_KP_ENTER;
        case SDLK_TAB:
        case SDLK_KP_TAB:
            return VTERM_KEY_TAB;
        case SDLK_BACKSPACE:
        case SDLK_KP_BACKSPACE:
            return VTERM_KEY_BACKSPACE;
        case SDLK_ESCAPE:
            return VTERM_KEY_ESCAPE;
        case SDLK_UP:
            return VTERM_KEY_UP;
        case SDLK_DOWN:
            return VTERM_KEY_DOWN;
        case SDLK_LEFT:
            return VTERM_KEY_LEFT;
        case SDLK_RIGHT:
            return VTERM_KEY_RIGHT;
        case SDLK_INSERT:
            return VTERM_KEY_INS;
        case SDLK_DELETE:
            return VTERM_KEY_DEL;
        case SDLK_HOME:
            return VTERM_KEY_HOME;
        case SDLK_END:
            return VTERM_KEY_END;
        case SDLK_PAGEUP:
            return VTERM_KEY_PAGEUP;
        case SDLK_PAGEDOWN:
            return VTERM_KEY_PAGEDOWN;
        // SDL numbers the keypad 1..9,0; libvterm numbers 0..9.
        case SDLK_KP_0:
            return VTERM_KEY_KP_0;
        case SDLK_KP_1:
            return VTERM_KEY_KP_1;
        case SDLK_KP_2:
            return VTERM_KEY_KP_2;
        case SDLK_KP_3:
            return VTERM_KEY_KP_3;
        case SDLK_KP_4:
            return VTERM_KEY_KP_4;
        case SDLK_KP_5:
            return VTERM_KEY_KP_5;
        case SDLK_KP_6:
            return VTERM_KEY_KP_6;
        case SDLK_KP_7:
            return VTERM_KEY_KP_7;
        case SDLK_KP_8:
            return VTERM_KEY_KP_8;
        case SDLK_KP_9:
            return VTERM_KEY_KP_9;
        case SDLK_KP_MULTIPLY:
            return VTERM_KEY_KP_MULT;
        case SDLK_KP_PLUS:
            return VTERM_KEY_KP_PLUS;
        case SDLK_KP_COMMA:
            return VTERM_KEY_KP_COMMA;
        case SDLK_KP_MINUS:
            return VTERM_KEY_KP_MINUS;
        case SDLK_KP_PERIOD:
            return VTERM_KEY_KP_PERIOD;
        case SDLK_KP_DIVIDE:
            return VTERM_KEY_KP_DIVIDE;
        case SDLK_KP_EQUALS:
            return VTERM_KEY_KP_EQUAL;
        default:
            break;
    }
    if (keycode >= SDLK_F1 && keycode <= SDLK_F12) {
        return static_cast<VTermKey>(VTERM_KEY_FUNCTION_0 +
                                     (keycode - SDLK_F1) + 1);
    }
    return VTERM_KEY_NONE;
}

// kitty's modifier parameter: 1 + Shift(1) + Alt(2) + Ctrl(4) + Super(8).
// SDL's GUI bit is Super; Hyper/Meta and the lock bits do not participate.
int kittyModifier(uint16_t sdlMod) {
    int mods = 1;
    if (sdlMod & SDL_KMOD_SHIFT) mods += 1;
    if (sdlMod & SDL_KMOD_ALT) mods += 2;
    if (sdlMod & SDL_KMOD_CTRL) mods += 4;
    if (sdlMod & SDL_KMOD_GUI) mods += 8;
    return mods;
}

// The unshifted codepoint a key reports under the protocols, or 0 when it has
// no plain ASCII form. Letters fold to lower case and the printable range
// matches the traditional layer; other keys keep their existing encoding.
uint32_t protocolKeyCodepoint(uint32_t keycode) {
    uint32_t cp = keycode;
    if (cp >= 'A' && cp <= 'Z') cp += 0x20;
    if (cp < 0x20 || cp > 0x7e) return 0;
    return cp;
}

// kitty keyboard flag 1, "disambiguate escape codes". Returns true when the
// key was consumed; false lets the traditional layers encode it, which is how
// plain text keys and the Enter/Tab/Backspace exception keep their legacy
// bytes. `mods` follows kitty's formula.
bool encodeKittyKey(const Core& c, uint32_t keycode, uint16_t sdlMod) {
    const bool shift = (sdlMod & SDL_KMOD_SHIFT) != 0;
    const bool ctrl = (sdlMod & SDL_KMOD_CTRL) != 0;
    const bool alt = (sdlMod & SDL_KMOD_ALT) != 0;
    const int mods = kittyModifier(sdlMod);
    const bool modified = mods != 1;

    switch (keycode) {
        case SDLK_ESCAPE:
            emitSequence(c, modified ? fmt::format("\x1b[27;{}u", mods)
                                     : std::string("\x1b[27u"));
            return true;
        case SDLK_RETURN:
        case SDLK_RETURN2:
            // Enter is one of kitty's legacy exceptions, so flag 1 alone
            // cannot tell Shift+Enter from Enter. No modifier keeps
            // libvterm's path so line-feed mode still applies.
            if (!modified) return false;
            emitSequence(c, alt ? "\x1b\r" : "\r");
            return true;
        case SDLK_TAB:
            if (ctrl && shift) {
                // fixterms: Ctrl+Shift+Tab is CSI 9;6u rather than the old
                // CSI 1;5Z form.
                emitSequence(c, fmt::format("\x1b[9;{}u", mods));
                return true;
            }
            if (!modified) return false;
            if (shift) {
                emitSequence(c, alt ? "\x1b\x1b[Z" : "\x1b[Z");
            } else {
                emitSequence(c, alt ? "\x1b\t" : "\t");
            }
            return true;
        case SDLK_BACKSPACE:
            // Backspace is the third legacy exception. Ctrl+Backspace keeps
            // this engine's xterm byte instead of DEL.
            if (!modified) return false;
            if (ctrl) {
                emitSequence(c, alt ? "\x1b\x08" : "\x08");
            } else {
                emitSequence(c, alt ? "\x1b\x7f" : "\x7f");
            }
            return true;
        default:
            break;
    }

    // Ctrl/Alt combinations of printable keys report the unshifted codepoint.
    // Plain and Shift-only keys stay on SDL's TEXT_INPUT path.
    if (!ctrl && !alt) return false;
    const uint32_t cp = protocolKeyCodepoint(keycode);
    if (cp == 0) return false;
    emitSequence(c, fmt::format("\x1b[{};{}u", cp, mods));
    return true;
}

// xterm modifyOtherKeys level 2: modified text keys become
// CSI 27 ; modifier ; codepoint ~. Enter/Tab/Backspace are included, which is
// what separates Shift+Enter from Enter where kitty flag 1 cannot.
bool encodeModifyOtherKeysKey(const Core& c, uint32_t keycode,
                              uint16_t sdlMod) {
    const bool ctrl = (sdlMod & SDL_KMOD_CTRL) != 0;
    const bool alt = (sdlMod & SDL_KMOD_ALT) != 0;
    const int mods = kittyModifier(sdlMod);
    if (mods == 1) return false;  // unmodified keys keep their legacy bytes

    switch (keycode) {
        case SDLK_RETURN:
        case SDLK_RETURN2:
            emitSequence(c, fmt::format("\x1b[27;{};13~", mods));
            return true;
        case SDLK_TAB:
            emitSequence(c, fmt::format("\x1b[27;{};9~", mods));
            return true;
        case SDLK_BACKSPACE:
            emitSequence(c, fmt::format("\x1b[27;{};127~", mods));
            return true;
        default:
            break;
    }

    if (!ctrl && !alt) return false;
    const uint32_t cp = protocolKeyCodepoint(keycode);
    if (cp == 0) return false;
    emitSequence(c, fmt::format("\x1b[27;{};{}~", mods, cp));
    return true;
}

// Resolves a displayed row to either a scrollback line or a live grid row.
// `gridY` is -1 for history rows.
struct RowRef {
    const HistoryLine* history = nullptr;
    int gridY = -1;
};

bool resolveRow(const Core& c, int y, RowRef* out) {
    if (y < 0 || y >= c.rows) return false;
    if (!c.modes.altScreen && c.scrollOffset > 0) {
        const int lines = static_cast<int>(c.history.size());
        const int virtualRow = lines - c.scrollOffset + y;
        if (virtualRow < 0) return false;
        if (virtualRow < lines) {
            out->history = &c.history[static_cast<size_t>(virtualRow)];
            return true;
        }
        out->gridY = virtualRow - lines;
    } else {
        out->gridY = y;
    }
    return out->gridY >= 0 && out->gridY < c.rows;
}

// Fills the live-grid cluster cache for one row and records whether the row has
// any clusters at all. Runs at most once per row per content mutation, so a
// cluster-free screen pays one pass per repaint instead of one failed lookup
// per cell. A row the cache cap cannot hold is still marked scanned: its
// clusters simply render as their base codepoint.
void scanClusterRow(const Core& c, int gridY) {
    if (!c.screen || gridY < 0 || gridY >= c.rows) return;
    uint8_t& state = c.clusterRows[static_cast<size_t>(gridY)];
    if (state != 0) return;

    const int absRow = static_cast<int>(c.history.size()) + gridY;
    bool any = false;
    for (int x = 0; x < c.cols; ++x) {
        VTermScreenCell vc{};
        if (!vterm_screen_get_cell(c.screen, VTermPos{.row = gridY, .col = x},
                                   &vc)) {
            continue;
        }
        ClusterEntry entry;
        if (!clusterFromVTerm(vc, &entry)) continue;
        any = true;
        if (c.clusters.size() >= kMaxCachedClusters) {
            state = 2;
            return;
        }
        c.clusters[clusterKey(absRow, x)] = entry;
    }
    state = any ? 2 : 1;
}

}  // namespace

struct VTermEngine::Impl final : Core {};

VTermEngine::VTermEngine() : impl_(std::make_unique<Impl>()) {
    impl_->graphicsEpoch =
        nextGraphicsEpoch.fetch_add(1, std::memory_order_relaxed);
}

VTermEngine::~VTermEngine() { shutdown(); }

bool VTermEngine::init(int cols, int rows, OutputFn output,
                       std::string* err) {
    shutdown();
    if (cols <= 0 || rows <= 0) {
        if (err) *err = "invalid terminal size";
        return false;
    }

    Core& c = *impl_;
    c.cols = cols;
    c.rows = rows;
    c.rowDirty.assign(static_cast<size_t>(rows), 1);
    c.clusterRows.assign(static_cast<size_t>(rows), 0);
    c.clusters.clear();
    // Keep the generation monotonic across re-init so a renderer cache keyed
    // on this screen's address cannot replay commands from a previous life.
    ++c.generation;
    // A re-initialised engine restarts the absolute-row space at 0, so the
    // eviction counter must restart with it (App treats a decrease as "the
    // screen was replaced" and drops its selection).
    c.evictedLines = 0;
    c.modes = TermModes{};
    c.cursorVisible = true;
    c.cursorBlink = c.defaultBlink;
    c.modes.cursorVisible = true;
    c.modes.cursorBlink = c.defaultBlink;
    c.modes.cursorShape = c.defaultShape;
    c.output = std::move(output);

    c.vt = vterm_new(rows, cols);
    if (!c.vt) {
        shutdown();
        if (err) *err = "vterm_new failed";
        return false;
    }
    vterm_set_utf8(c.vt, 1);
    vterm_output_set_callback(c.vt, &onOutput, &c);

    c.state = vterm_obtain_state(c.vt);
    c.screen = vterm_obtain_screen(c.vt);
    if (!c.state || !c.screen) {
        shutdown();
        if (err) *err = "vterm state/screen unavailable";
        return false;
    }

    vterm_screen_set_callbacks(c.screen, &kScreenCallbacks, &c);
    vterm_screen_set_unrecognised_fallbacks(c.screen, &kUnrecognisedFallbacks,
                                            &c);
    // OSC 52 needs a scratch buffer for base64 decoding and for encoding query
    // replies. Core owns it so libvterm's pointer stays valid for the whole
    // engine lifetime.
    vterm_state_set_selection_callbacks(c.state, &kSelectionCallbacks, &c,
                                        c.selectionBuffer.data(),
                                        c.selectionBuffer.size());
    vterm_screen_enable_altscreen(c.screen, 1);
    vterm_screen_enable_reflow(c.screen, 1);
    vterm_screen_set_damage_merge(c.screen, VTERM_DAMAGE_ROW);
    c.graphics.reset();
    c.clearCarry.clear();
    vterm_screen_reset(c.screen, 1);
    // Reset clears the flag, so opt in to the continuation-aware callback last.
    vterm_screen_callbacks_has_pushline4(c.screen);

    // The protocol state is engine-owned rather than libvterm's, so start
    // from a clean slate even though shutdown() above already cleared it.
    c.kittyPrimary = KittyKeyStack{};
    c.kittyAlt = KittyKeyStack{};
    c.modifyOtherKeys = 0;
    c.kittyPending.clear();
    publishKeyProtocolModes(c);

    // The hard reset emits the VT default cursor properties, so reapply the
    // configured defaults afterwards. A later DECSCUSR still overrides them.
    c.cursorBlink = c.defaultBlink;
    c.modes.cursorBlink = c.defaultBlink;
    c.modes.cursorShape = c.defaultShape;

    markAllDirty();
    return true;
}

void VTermEngine::shutdown() {
    Core& c = *impl_;
    if (c.vt) vterm_free(c.vt);
    c.vt = nullptr;
    c.screen = nullptr;
    c.state = nullptr;
    c.output = nullptr;
    c.rowDirty.clear();
    c.rowScratch.clear();
    c.clusters.clear();
    c.clusterRows.clear();
    c.cols = 0;
    c.rows = 0;
    c.modes = TermModes{};
    c.cursorVisible = true;
    c.cursorBlink = true;
    clearHistoryStorage(c);
    c.scrollOffset = 0;
    c.title.clear();
    c.bells = 0;
    c.notifications.clear();
    c.notification.reset();
    c.marks.clear();
    c.osc133.clear();
    c.osc133Overflow = false;
    c.workingDirectory.clear();
    c.osc7.clear();
    c.osc7Overflow = false;
    clearAllHyperlinks(c);
    c.osc8Pending.clear();
    c.osc8Discarding = false;
    c.kittyPending.clear();
    c.kittyPrimary = KittyKeyStack{};
    c.kittyAlt = KittyKeyStack{};
    c.modifyOtherKeys = 0;
    // The hooks reference the application; clearing them here guarantees a
    // torn-down engine can never call back into it.
    c.clipboardWrite = nullptr;
    c.clipboardRead = nullptr;
    c.osc52Payload.clear();
    c.osc52Overflow = false;
    c.reflowInProgress = false;
    c.reflowEvictedLines = 0;
    c.graphics.reset();
    c.clearCarry.clear();
}

void VTermEngine::setScrollbackLimit(size_t bytes) {
    Core& c = *impl_;
    c.historyLimit = bytes;
    int evicted = 0;
    while (!c.history.empty() && c.historyBytes > c.historyLimit) {
        c.historyBytes -= historyLineBytes(c.history.front());
        releaseHistoryLine(c, std::move(c.history.front()));
        c.history.pop_front();
        ++evicted;
    }
    if (bytes == 0) {
        evicted += static_cast<int>(c.history.size());
        clearHistoryStorage(c);
    }
    if (c.history.empty()) releaseCapacity(c.history);
    // Same anchoring rule as the eviction inside appendHistory().
    const uint64_t graphicsBefore = c.graphics.revision();
    c.graphics.releaseUnreferencedImages();
    if (c.graphics.revision() != graphicsBefore) ++c.generation;
    evictAnchoredRows(c, evicted);
    clearClusters(c);
    if (c.clusters.empty()) releaseCapacity(c.clusters);
    clampScroll(c);
}

void VTermEngine::clearScrollback() {
    Core& c = *impl_;
    // Same anchoring rule as onSbClear(): every history line disappears, so
    // marks in the saved prefix go with their content and grid marks shift
    // down by the evicted count.
    const int evicted = static_cast<int>(c.history.size());
    clearHistoryStorage(c);
    releaseCapacity(c.history);
    c.scrollOffset = 0;
    clearClusters(c);
    releaseCapacity(c.clusters);
    c.graphics.releaseUnreferencedImages();
    evictAnchoredRows(c, evicted);
    shrinkCapacity(c.marks);
    shrinkCapacity(c.hyperlinks);
    // The rendered rows may have come from the saved lines and the rail's
    // anchors moved: repaint the whole grid and announce the generation.
    markAllDirty();
    ++c.generation;
}

void VTermEngine::releaseIdleMemory() {
    Core& c = *impl_;
    // Live screen, scrollback, marks, links and graphics stay intact; only
    // spare capacity and temporary parser buffers go back.
    clearHistoryPool(c);
    if (c.history.empty()) releaseCapacity(c.history);
    if (c.clusters.empty()) {
        releaseCapacity(c.clusters);
    } else {
        c.clusters.rehash(c.clusters.size());
    }
    shrinkCapacity(c.rowDirty);
    shrinkCapacity(c.rowScratch);
    shrinkCapacity(c.clusterRows);
    shrinkCapacity(c.marks);
    shrinkCapacity(c.hyperlinks);
    if (c.notifications.empty()) releaseCapacity(c.notifications);
    c.notification.releaseIdleMemory();

    releaseIdleString(c.title);
    releaseIdleString(c.workingDirectory);
    releaseIdleString(c.osc133);
    releaseIdleString(c.osc7);
    releaseIdleString(c.osc8Pending);
    releaseIdleString(c.kittyPending);
    releaseIdleString(c.clearCarry);
    releaseIdleString(c.osc52Payload);
    if (c.openHyperlink.active) {
        shrinkCapacity(c.openHyperlink.uri);
    } else {
        releaseCapacity(c.openHyperlink.uri);
    }
    c.graphics.releaseIdleMemory();
}

void VTermEngine::setCursorDefaults(int shape, bool blink) {
    Core& c = *impl_;
    c.defaultShape = (shape >= 1 && shape <= 3) ? shape : 1;
    c.defaultBlink = blink;
    if (!c.vt) return;
    // Config reload: apply immediately; a later DECSCUSR still wins.
    c.modes.cursorShape = c.defaultShape;
    c.modes.cursorBlink = c.defaultBlink;
    c.cursorBlink = c.defaultBlink;
    markAllDirty();
    ++c.generation;
}

void VTermEngine::setOptionKeyMode(OptionKeyMode mode) {
    impl_->optionKeyMode = mode;
}

void VTermEngine::setClipboardHooks(ClipboardWriteFn write,
                                    ClipboardReadFn read) {
    impl_->clipboardWrite = std::move(write);
    impl_->clipboardRead = std::move(read);
}

void VTermEngine::setOsc52Mode(Osc52Mode mode) {
    impl_->osc52Mode = mode;
}

void VTermEngine::feed(std::string_view bytes) {
    Core& c = *impl_;
    if (!c.vt || !c.screen || bytes.empty()) return;
    // Any write may rewrite arbitrary cells; the cached clusters describe the
    // screen as it was before this call.
    clearClusters(c);
    // A full ED/RIS or any partial erase drops placements before the same
    // write can add new ones.
    const EraseScanResult erase = scanEraseSequences(&c.clearCarry, bytes);
    if (erase.any) {
        c.graphics.clearPlacements();
    }
    // RIS resets the terminal; ED 2 replaces every live cell but leaves the
    // saved lines alone. ED 3 reaches us through sb_clear instead.
    if (erase.reset) {
        clearAllHyperlinks(c);
    } else if (erase.fullScreen) {
        trimHyperlinksToHistory(c);
    }
    const uint64_t graphicsBefore = c.graphics.revision();
    feedSequences(c, bytes);
    vterm_screen_flush_damage(c.screen);
    // An APC/DCS can change graphics without touching a text cell, so row
    // damage alone would leave the frame unrepainted.
    if (c.graphics.revision() != graphicsBefore) ++c.generation;
    if (anyDirty()) ++c.generation;
}

// Captures the live grid's logical-line structure just before a resize, so
// grid marks can be remapped after vterm_set_size() re-wrapped the buffer.
// Content widths mirror libvterm's line_popcount() and continuation flags
// come from the state layer; `newCols` is the pending width because each
// line's new height is ceil(width / newCols).
std::vector<ReflowLine> captureReflowLines(const Core& c, int newCols) {
    std::vector<ReflowLine> lines;
    if (!c.state || !c.screen || c.cols <= 0 || c.rows <= 0) return lines;

    std::vector<int> widths(static_cast<size_t>(c.rows), 0);
    std::vector<uint8_t> continuation(static_cast<size_t>(c.rows), 0);
    for (int y = 0; y < c.rows; ++y) {
        const VTermLineInfo* info = vterm_state_get_lineinfo(c.state, y);
        continuation[static_cast<size_t>(y)] =
            info && info->continuation ? 1 : 0;
        // Same "last non-blank cell" rule as line_popcount(): a wide-cell
        // right half counts as content.
        int last = -1;
        for (int x = 0; x < c.cols; ++x) {
            VTermScreenCell vc{};
            if (vterm_screen_get_cell(c.screen, VTermPos{.row = y, .col = x},
                                      &vc) &&
                vc.chars[0] != 0) {
                last = x;
            }
        }
        widths[static_cast<size_t>(y)] = last + 1;
    }

    int start = 0;
    for (int y = 0; y < c.rows; ++y) {
        const bool endsLine = y == c.rows - 1 || continuation[y + 1] == 0;
        if (!endsLine) continue;
        ReflowLine line;
        line.startRow = start;
        line.oldHeight = y - start + 1;
        int width = 0;
        for (int r = start; r <= y; ++r) {
            // A row followed by a continuation row counts as full-width: its
            // trailing blanks are part of the logical line.
            width += (r < y) ? c.cols : widths[static_cast<size_t>(r)];
        }
        line.blank = width == 0;
        line.newHeight = width == 0 ? 1 : (width + newCols - 1) / newCols;
        lines.push_back(line);
        start = y + 1;
    }
    return lines;
}

void VTermEngine::resize(int cols, int rows) {
    Core& c = *impl_;
    if (!c.vt || !c.screen) return;
    if (cols <= 0 || rows <= 0) return;
    if (cols == c.cols && rows == c.rows) return;

    // Grid marks and live hyperlinks need the old grid's logical-line map to
    // survive the re-wrap. The alt screen's buffer is not tracked (its
    // lineinfo/cells belong to a different buffer), so anchors there are left
    // to the conservative discard path below.
    std::vector<ReflowLine> reflowLines;
    const int oldHistory = static_cast<int>(c.history.size());
    const int oldCols = c.cols;
    bool hasLiveLinks = c.openHyperlink.active;
    for (const Hyperlink& link : c.hyperlinks) {
        if (link.endRow >= oldHistory) {
            hasLiveLinks = true;
            break;
        }
    }
    int oldGridRows = -1;
    int cursorRow = -1;
    if ((!c.marks.empty() || hasLiveLinks) && !c.modes.altScreen) {
        reflowLines = captureReflowLines(c, cols);
        oldGridRows = c.rows;
        VTermPos pos{};
        if (c.state) vterm_state_get_cursorpos(c.state, &pos);
        cursorRow = pos.row;
    }
    c.reflowInProgress = !c.marks.empty() || hasLiveLinks;
    vterm_set_size(c.vt, rows, cols);
    c.reflowInProgress = false;
    c.cols = cols;
    c.rows = rows;
    // Cell coordinates from the old grid are meaningless on the new one.
    c.graphics.clearPlacements();
    if (c.modes.altScreen) {
        // libvterm reflows only the primary grid; the alternate buffer's live
        // links have no safe mapping and are discarded.
        trimHyperlinksToHistory(c);
    }
    c.rowDirty.assign(static_cast<size_t>(rows), 1);
    c.clusterRows.assign(static_cast<size_t>(rows), 0);
    c.clusters.clear();
    clampScroll(c);
    markAllDirty();
    vterm_screen_flush_damage(c.screen);
    ++c.generation;

    // Remap grid marks and live hyperlink intervals into the re-wrapped
    // buffer, then apply the eviction shift the reflow deferred. The clamp
    // bound is the pre-eviction row space's last row (current history + the
    // deferred evictions): the blank-line overflow corner can land one row
    // past the live grid.
    if (oldGridRows >= 0) {
        const int preEvictionLast =
            static_cast<int>(c.history.size()) + c.reflowEvictedLines + rows -
            1;
        for (CommandMark& mark : c.marks) {
            mark.row = remapMarkAfterReflow(reflowLines, oldGridRows, rows,
                                            oldHistory, mark.row, cursorRow);
            mark.row = std::clamp(mark.row, 0, std::max(0, preEvictionLast));
        }
        struct LinkCell {
            int row = 0;
            int col = 0;
            bool mapped = true;
        };
        // A hyperlink endpoint is a cell, not just a row: when a logical line
        // re-wraps, a column offset moves to a different row and column. The
        // line's new start comes from the same command-mark reflow map; the
        // offset inside the line is then laid out at the new width. Verbatim
        // rows keep their columns, and rows the reflow discards make the whole
        // link unmappable.
        const auto remapLinkCell = [&](int row, int col) -> LinkCell {
            const int lastRow = std::max(0, preEvictionLast);
            if (row < oldHistory) {
                return LinkCell{row, std::clamp(col, 0, cols), true};
            }
            if (reflowLines.empty() || oldGridRows <= 0 || oldCols <= 0 ||
                cols <= 0) {
                const int mapped =
                    remapMarkAfterReflow(reflowLines, oldGridRows, rows,
                                         oldHistory, row, cursorRow);
                return LinkCell{std::clamp(mapped, 0, lastRow),
                                std::clamp(col, 0, cols), true};
            }
            const int gridRow =
                std::clamp(row - oldHistory, 0, oldGridRows - 1);
            size_t index = reflowLines.size() - 1;
            for (size_t i = 0; i < reflowLines.size(); ++i) {
                const int lineRows =
                    std::max(1, reflowLines[i].oldHeight);
                if (gridRow < reflowLines[i].startRow + lineRows) {
                    index = i;
                    break;
                }
            }
            const ReflowLine& line = reflowLines[index];
            const ReflowPlacement placement = reflowPlacementAfterReflow(
                reflowLines, oldGridRows, rows, oldHistory, row, cursorRow);
            if (placement == ReflowPlacement::Dropped) {
                return LinkCell{0, 0, false};
            }
            if (placement == ReflowPlacement::Placed && !line.blank) {
                const int firstAbs = oldHistory + line.startRow;
                const int firstNew = remapMarkAfterReflow(
                    reflowLines, oldGridRows, rows, oldHistory, firstAbs,
                    cursorRow);
                const long long offset =
                    static_cast<long long>(gridRow - line.startRow) * oldCols +
                    std::clamp(col, 0, oldCols);
                const int mappedRow =
                    firstNew + static_cast<int>(offset / cols);
                const int mappedCol = static_cast<int>(offset % cols);
                return LinkCell{std::clamp(mappedRow, 0, lastRow),
                                std::clamp(mappedCol, 0, cols), true};
            }
            const int mapped = remapMarkAfterReflow(
                reflowLines, oldGridRows, rows, oldHistory, row, cursorRow);
            return LinkCell{std::clamp(mapped, 0, lastRow),
                            std::clamp(col, 0, cols), true};
        };
        std::vector<Hyperlink> kept;
        kept.reserve(c.hyperlinks.size());
        for (Hyperlink& link : c.hyperlinks) {
            if (link.endRow < oldHistory) {
                kept.push_back(std::move(link));
                continue;
            }
            const LinkCell start = remapLinkCell(link.startRow, link.startCol);
            const LinkCell end = remapLinkCell(link.endRow, link.endCol);
            if (!start.mapped || !end.mapped) continue;
            link.startRow = start.row;
            link.startCol = start.col;
            link.endRow = end.row;
            link.endCol = end.col;
            // A mapping that collapses or reverses the interval cannot be
            // trusted to describe the same cells; drop the link rather than
            // point it at unrelated text.
            if (!hyperlinkValid(link)) continue;
            kept.push_back(std::move(link));
        }
        c.hyperlinks = std::move(kept);
        if (c.openHyperlink.active) {
            const LinkCell start = remapLinkCell(c.openHyperlink.startRow,
                                                 c.openHyperlink.startCol);
            if (start.mapped) {
                c.openHyperlink.startRow = start.row;
                c.openHyperlink.startCol = start.col;
            } else {
                c.openHyperlink = OpenHyperlink{};
            }
        }
        ++c.generation;
    }
    if (c.reflowEvictedLines > 0 &&
        (!c.marks.empty() || !c.hyperlinks.empty() ||
         c.openHyperlink.active)) {
        evictAnchoredRows(c, c.reflowEvictedLines);
        ++c.generation;
    }
    c.reflowEvictedLines = 0;
}

void VTermEngine::keyEvent(uint32_t sdlKeycode, uint16_t sdlMod,
                           bool pressed) {
    Core& c = *impl_;
    if (!c.vt || !pressed) return;

    const bool hasShift = (sdlMod & SDL_KMOD_SHIFT) != 0;
    const bool hasCtrl = (sdlMod & SDL_KMOD_CTRL) != 0;
    const bool hasAlt = (sdlMod & SDL_KMOD_ALT) != 0;
    const bool hasGui = (sdlMod & SDL_KMOD_GUI) != 0;

    // Single bytes go straight to the PTY queue so they keep their order with
    // the bytes libvterm emits for neighbouring keys.
    const auto emitByte = [&c](uint8_t byte) {
        if (!c.output) return;
        const char ch = static_cast<char>(byte);
        c.output(std::string_view(&ch, 1));
    };

    if (c.optionKeyMode != OptionKeyMode::Native) {
        // Both macOS policies map pure Option+Left/Right to the word-motion
        // sequences Terminal.app uses. Meta mode shares this rule so enabling
        // Meta never breaks word movement.
        if (hasAlt && !hasCtrl && !hasGui && !hasShift &&
            (sdlKeycode == SDLK_LEFT || sdlKeycode == SDLK_RIGHT)) {
            if (c.output) {
                c.output(sdlKeycode == SDLK_LEFT ? "\x1b" "b" : "\x1b" "f");
            }
            return;
        }
        // Compose mode: pure Option+printable belongs to SDL's TEXT_INPUT,
        // which delivers the layout's composed character. Special keys
        // (Backspace, Delete, arrows, ...) stay below; Ctrl/GUI combinations
        // are not composition either.
        if (c.optionKeyMode == OptionKeyMode::MacCompose && hasAlt &&
            !hasCtrl && !hasGui && sdlKeycode >= 0x20 && sdlKeycode <= 0x7e) {
            return;
        }
    }

    // macOS Cmd editing keys: readline line motion and kill commands, matching
    // the system text fields. Only the two Mac policies translate GUI; Linux's
    // Native mode never sees Cmd semantics. Shift is allowed (Cmd+Shift+Left
    // still means line start).
    if (c.optionKeyMode != OptionKeyMode::Native && hasGui && !hasCtrl &&
        !hasAlt) {
        uint8_t byte = 0;
        bool matched = true;
        switch (sdlKeycode) {
            case SDLK_LEFT: byte = 0x01; break;      // ^A
            case SDLK_RIGHT: byte = 0x05; break;     // ^E
            case SDLK_BACKSPACE: byte = 0x15; break; // ^U
            case SDLK_DELETE: byte = 0x0B; break;    // ^K
            default: matched = false; break;
        }
        if (matched) {
            emitByte(byte);
            return;
        }
    }

    // The keyboard protocols sit between the platform's Option/Cmd policy and
    // the traditional control bytes. kitty flag 1 wins when both are enabled;
    // modifyOtherKeys 2 only sees the keys kitty leaves on the legacy path.
    if ((activeKittyStack(c).current() & kKittyDisambiguateEscapeCodes) != 0) {
        if (encodeKittyKey(c, sdlKeycode, sdlMod)) return;
    } else if (c.modifyOtherKeys == 2) {
        if (encodeModifyOtherKeysKey(c, sdlKeycode, sdlMod)) return;
    }

    // Traditional control bytes for Ctrl combinations (Ctrl+I/J/M, Ctrl+[,
    // Ctrl+Backspace, Ctrl+Enter, ...). libvterm's CSI u encoding for these is
    // not understood by stock zsh/bash readline, so emit the legacy byte
    // directly. Alt and GUI combinations keep their own encodings; Shift is
    // matched against the unshifted keycode.
    if (hasCtrl && !hasAlt && !hasGui) {
        if (const std::optional<uint8_t> byte =
                legacyControlByte(sdlKeycode, hasShift)) {
            emitByte(*byte);
            return;
        }
    }

    const VTermModifier mods = toVTermMods(sdlMod);
    const VTermKey key = mapSpecialKey(sdlKeycode);
    if (key != VTERM_KEY_NONE) {
        vterm_keyboard_key(c.vt, key, mods);
        return;
    }

    // Plain printable keys arrive through SDL_EVENT_TEXT_INPUT; only the
    // modified forms (Ctrl/Alt) need to be encoded here.
    if (!hasCtrl && !hasAlt) return;

    uint32_t cp = sdlKeycode;
    if (cp >= 'A' && cp <= 'Z') cp += 0x20;
    if (cp < 0x20 || cp > 0x7e) return;
    vterm_keyboard_unichar(c.vt, cp, mods);
}

void VTermEngine::textInput(std::string_view utf8) {
    Core& c = *impl_;
    if (!c.vt || utf8.empty()) return;

    const char* p = utf8.data();
    size_t remaining = utf8.size();
    while (remaining > 0) {
        const Uint32 cp = SDL_StepUTF8(&p, &remaining);
        if (cp == 0) break;
        if (cp < 0x20 || cp == 0x7f) continue;  // C0 controls and DEL
        vterm_keyboard_unichar(c.vt, cp, VTERM_MOD_NONE);
    }
}

void VTermEngine::mouseMove(int col, int row, uint16_t sdlMod) {
    Core& c = *impl_;
    if (!c.vt) return;
    if (col < 0 || row < 0 || col >= c.cols || row >= c.rows) return;
    if (c.scrollOffset > 0) return;  // viewport is not the live screen
    vterm_mouse_move(c.vt, row, col, toVTermMods(sdlMod));
}

void VTermEngine::mouseButton(int sdlButton, bool pressed, uint16_t sdlMod) {
    Core& c = *impl_;
    if (!c.vt) return;
    if (sdlButton < 1 || sdlButton > 3) return;
    if (c.scrollOffset > 0) return;
    vterm_mouse_button(c.vt, sdlButton, pressed, toVTermMods(sdlMod));
}

void VTermEngine::mouseWheel(int steps, uint16_t sdlMod) {
    Core& c = *impl_;
    if (!c.vt || steps == 0) return;
    const int button = steps > 0 ? 4 : 5;
    const int count = std::min(steps > 0 ? steps : -steps, 10);
    for (int i = 0; i < count; ++i) {
        vterm_mouse_button(c.vt, button, true, toVTermMods(sdlMod));
        vterm_mouse_button(c.vt, button, false, toVTermMods(sdlMod));
    }
}

void VTermEngine::focusEvent(bool focused) {
    Core& c = *impl_;
    if (!c.vt || !c.state || !c.modes.focusEvents) return;
    if (focused) {
        vterm_state_focus_in(c.state);
    } else {
        vterm_state_focus_out(c.state);
    }
}

void VTermEngine::sendPaste(std::string_view text) {
    Core& c = *impl_;
    if (!c.vt) return;
    // libvterm keeps DECSET 2004 in its state but exposes no getter, and
    // modes.bracketedPaste cannot be observed through settermprop. Its own
    // paste markers therefore are the only correct way to honour the mode.
    vterm_keyboard_start_paste(c.vt);
    if (!text.empty() && c.output) c.output(text);
    vterm_keyboard_end_paste(c.vt);
}

void VTermEngine::sendControlByte(uint8_t byte) {
    Core& c = *impl_;
    if (!c.vt || !c.output) return;
    const char ch = static_cast<char>(byte);
    c.output(std::string_view(&ch, 1));
}

const TermModes& VTermEngine::modes() const { return impl_->modes; }

const std::string& VTermEngine::title() const { return impl_->title; }

const std::string& VTermEngine::workingDirectory() const {
    return impl_->workingDirectory;
}

int VTermEngine::takeBellCount() {
    const int count = impl_->bells;
    impl_->bells = 0;
    return count;
}

std::optional<VTermEngine::Notification> VTermEngine::takeNotification() {
    if (impl_->notifications.empty()) return std::nullopt;
    Notification note = std::move(impl_->notifications.front());
    impl_->notifications.pop_front();
    return note;
}

std::vector<VTermEngine::Notification> VTermEngine::drainNotifications() {
    std::vector<Notification> out;
    out.reserve(impl_->notifications.size());
    while (!impl_->notifications.empty()) {
        out.push_back(std::move(impl_->notifications.front()));
        impl_->notifications.pop_front();
    }
    return out;
}

void VTermEngine::setCellPixelSize(int width, int height) {
    impl_->graphics.setCellSize(width, height);
}

void VTermEngine::releaseGraphics() {
    Core& c = *impl_;
    const bool changed = c.graphics.imageCount() > 0 ||
                         !c.graphics.placements().empty();
    c.graphics.clearImages();
    if (changed) {
        markAllDirty();
        ++c.generation;
    }
}

std::span<const GraphicPlacement> VTermEngine::graphics() const {
    return impl_->graphics.placements();
}

const GraphicImage* VTermEngine::graphic(uint32_t id) const {
    return impl_->graphics.image(id);
}

uint64_t VTermEngine::graphicsEpoch() const { return impl_->graphicsEpoch; }

int VTermEngine::cols() const { return impl_->cols; }

int VTermEngine::rows() const { return impl_->rows; }

Cell VTermEngine::cell(int x, int y) const {
    const Core& c = *impl_;
    if (!c.screen || x < 0 || x >= c.cols) {
        return blankCell();
    }

    RowRef row;
    if (!resolveRow(c, y, &row)) return blankCell();
    if (row.history) {
        const HistoryLine& line = *row.history;
        if (static_cast<uint32_t>(x) >= line.cellCount) return blankCell();
        HistoryCursor cursor(line);
        HistoryCell cell;
        for (int col = 0; col <= x; ++col) {
            if (!cursor.next(&cell)) return blankCell();
        }
        return cellFromHistory(cell.cp, cell.kind, cell.style);
    }

    VTermScreenCell vc{};
    if (!vterm_screen_get_cell(c.screen, VTermPos{.row = row.gridY, .col = x},
                               &vc)) {
        return blankCell();
    }
    return cellFromVTerm(vc);
}

std::span<const uint32_t> VTermEngine::cellCluster(int x, int y) const {
    const Core& c = *impl_;
    if (!c.screen || x < 0 || x >= c.cols) return {};

    RowRef row;
    if (!resolveRow(c, y, &row)) return {};

    if (row.history) {
        const HistoryLine& line = *row.history;
        if (line.clusterCount == 0) return {};
        const uint32_t column = static_cast<uint32_t>(x);
        const uint32_t index = findHistoryCluster(line, column);
        const HistoryCluster* clusters = historyClusters(line);
        if (index >= line.clusterCount || clusters[index].col != column) {
            return {};
        }
        return clusters[index].entry.span();
    }

    // First touch of a live row scans it once; the row state then short
    // circuits every other column without touching the map.
    scanClusterRow(c, row.gridY);
    if (c.clusterRows[static_cast<size_t>(row.gridY)] != 2) return {};
    const auto it = c.clusters.find(
        clusterKey(static_cast<int>(c.history.size()) + row.gridY, x));
    if (it == c.clusters.end()) return {};
    return it->second.span();
}

std::span<const Cell> VTermEngine::row(int y) const {
    const Core& c = *impl_;
    if (!c.screen || c.cols <= 0) return {};

    RowRef ref;
    if (!resolveRow(c, y, &ref)) return {};

    // One shared scratch buffer: the span returned below is ephemeral by
    // contract, so a later row()/cell() call may overwrite it.
    std::vector<Cell>& scratch = impl_->rowScratch;
    const size_t cols = static_cast<size_t>(c.cols);
    scratch.resize(cols);

    if (ref.history) {
        // History lines drop their trailing blanks, so pad the tail to keep
        // the span length exactly cols().
        const HistoryLine& stored = *ref.history;
        const size_t copied =
            std::min(static_cast<size_t>(stored.cellCount), cols);
        HistoryCursor cursor(stored);
        HistoryCell decoded;
        size_t x = 0;
        while (x < copied && cursor.next(&decoded)) {
            scratch[x] = cellFromHistory(decoded.cp, decoded.kind,
                                         decoded.style);
            ++x;
        }
        std::fill(scratch.begin() + static_cast<std::ptrdiff_t>(x),
                  scratch.end(), blankCell());
    } else {
        const int absRow = static_cast<int>(c.history.size()) + ref.gridY;
        // scanClusterRow() may already have marked this row as clustered and
        // stopped at the cache cap. Starting from that state keeps the "has
        // clusters" bit even though this pass cannot insert every entry: the
        // entries already in the map must stay reachable through cellCluster().
        bool anyCluster =
            impl_->clusterRows[static_cast<size_t>(ref.gridY)] == 2;
        for (int x = 0; x < c.cols; ++x) {
            VTermScreenCell vc{};
            // A failed lookup has no cell; mirror cell() and emit a blank.
            if (!vterm_screen_get_cell(
                    c.screen, VTermPos{.row = ref.gridY, .col = x}, &vc)) {
                scratch[static_cast<size_t>(x)] = blankCell();
                continue;
            }
            scratch[static_cast<size_t>(x)] = cellFromVTerm(vc);
            // The row is materialised anyway, so record its clusters here:
            // cellCluster() then never has to re-fetch the row.
            ClusterEntry entry;
            if (clusterFromVTerm(vc, &entry)) {
                // A cluster the cap cannot hold still means the row has
                // clusters; the cell simply renders as its base codepoint.
                anyCluster = true;
                if (impl_->clusters.size() < kMaxCachedClusters) {
                    impl_->clusters[clusterKey(absRow, x)] = entry;
                }
            }
        }
        impl_->clusterRows[static_cast<size_t>(ref.gridY)] =
            anyCluster ? 2 : 1;
    }
    return std::span<const Cell>(scratch.data(), scratch.size());
}

CursorState VTermEngine::cursor() const {
    const Core& c = *impl_;
    CursorState cs;
    if (!c.state) return cs;
    VTermPos pos{};
    vterm_state_get_cursorpos(c.state, &pos);
    cs.x = pos.col;
    cs.y = pos.row;
    cs.visible = c.modes.cursorVisible && c.scrollOffset == 0;
    cs.blink = c.cursorBlink;
    cs.shape = c.modes.cursorShape;
    return cs;
}

int VTermEngine::historyLines() const {
    return static_cast<int>(impl_->history.size());
}

int VTermEngine::scrollOffset() const { return impl_->scrollOffset; }

void VTermEngine::scrollUp(int lines) {
    Core& c = *impl_;
    if (lines <= 0 || c.modes.altScreen) return;
    const int next = std::min(c.scrollOffset + lines,
                              static_cast<int>(c.history.size()));
    if (next == c.scrollOffset) return;
    c.scrollOffset = next;
    // Keep the side cache bounded to the cells the viewport can show.
    clearClusters(c);
    markAllDirty();
    ++c.generation;
}

void VTermEngine::scrollDown(int lines) {
    Core& c = *impl_;
    if (lines <= 0) return;
    const int next = std::max(0, c.scrollOffset - lines);
    if (next == c.scrollOffset) return;
    c.scrollOffset = next;
    clearClusters(c);
    markAllDirty();
    ++c.generation;
}

void VTermEngine::scrollToBottom() {
    Core& c = *impl_;
    if (c.scrollOffset == 0) return;
    c.scrollOffset = 0;
    clearClusters(c);
    markAllDirty();
    ++c.generation;
}

void VTermEngine::setScrollOffset(int offset) {
    Core& c = *impl_;
    // The alternate screen has no scrollback view: max offset 0.
    const int max = c.modes.altScreen ? 0 : static_cast<int>(c.history.size());
    const int next = std::clamp(offset, 0, max);
    if (next == c.scrollOffset) return;
    c.scrollOffset = next;
    clearClusters(c);
    markAllDirty();
    ++c.generation;
}

bool VTermEngine::rowWrapped(int y) const {
    const Core& c = *impl_;
    RowRef row;
    if (!c.state || !c.screen || !resolveRow(c, y, &row)) return false;
    if (row.history) return row.history->continuation;
    const VTermLineInfo* info = vterm_state_get_lineinfo(c.state, row.gridY);
    return info && info->continuation;
}

bool VTermEngine::rowWrappedAbsolute(int absoluteRow) const {
    return absRowWrapped(*impl_, absoluteRow);
}

std::pair<int, int> VTermEngine::logicalLineBounds(int absoluteRow) const {
    const Core& c = *impl_;
    const int historyCount = static_cast<int>(c.history.size());
    const int totalRows = historyCount + c.rows;
    if (totalRows <= 0) return {absoluteRow, absoluteRow};

    const int row = std::clamp(absoluteRow, 0, totalRows - 1);
    int first = row;
    // absRowContinuesPrevious() refuses the alternate screen's first live row:
    // it is a different buffer from the primary history, so a stored
    // continuation flag must not glue the two screens' logical lines together.
    // The primary screen's scrollback can genuinely wrap into its grid.
    while (absRowContinuesPrevious(c, first)) --first;
    int last = row;
    while (last + 1 < totalRows && absRowContinuesPrevious(c, last + 1)) ++last;
    return {first, last};
}

std::string VTermEngine::toUtf8(int x0, int y0, int x1, int y1) const {
    const Core& c = *impl_;
    std::string out;
    if (c.cols <= 0 || c.rows <= 0) return out;

    const SelRange range = normalizeSelection(x0, y0, x1, y1);
    const int startY = std::clamp(range.startY, 0, c.rows - 1);
    const int endY = std::clamp(range.endY, 0, c.rows - 1);
    if (range.startY < 0 && range.endY < 0) return out;
    if (range.startY >= c.rows) return out;

    std::string logical;
    for (int y = startY; y <= endY; ++y) {
        int firstX = (y == startY) ? range.startX : 0;
        int lastX = (y == endY) ? range.endX : c.cols - 1;
        firstX = std::clamp(firstX, 0, c.cols - 1);
        lastX = std::clamp(lastX, 0, c.cols - 1);

        // Materialise the row once; for history rows cell() would otherwise
        // re-decode the compact text from column zero for every column.
        const std::span<const Cell> rowCells = row(y);
        for (int x = firstX; x <= lastX; ++x) {
            const Cell v = rowCells.empty()
                               ? cell(x, y)
                               : rowCells[static_cast<size_t>(x)];
            if (v.isWideRight() || v.width() == 0) continue;
            appendUtf8(logical, v.cp == 0 ? ' ' : v.cp);
            // Combining marks and ZWJ parts live in the same cell; a copy that
            // dropped them would lose the grapheme the user selected.
            const std::span<const uint32_t> cluster = cellCluster(x, y);
            for (size_t i = 1; i < cluster.size(); ++i) {
                appendUtf8(logical, cluster[i]);
            }
        }

        const bool continues = y < endY && rowWrapped(y + 1);
        if (!continues) {
            trimTrailingSpaces(logical);
            out += logical;
            if (y < endY) out.push_back('\n');
            logical.clear();
        }
    }
    return out;
}

std::string VTermEngine::toUtf8Absolute(int x0, int row0, int x1,
                                        int row1) const {
    const Core& c = *impl_;
    std::string out;
    if (c.cols <= 0 || c.rows <= 0) return out;

    const int historyCount = static_cast<int>(c.history.size());
    const int totalRows = historyCount + c.rows;
    if (totalRows <= 0) return out;

    const SelRange range = normalizeSelection(x0, row0, x1, row1);
    if (range.startY < 0 && range.endY < 0) return out;
    if (range.startY >= totalRows) return out;

    const int startRow = std::clamp(range.startY, 0, totalRows - 1);
    const int endRow = std::clamp(range.endY, 0, totalRows - 1);

    std::string logical;
    for (int row = startRow; row <= endRow; ++row) {
        int firstX = (row == startRow) ? range.startX : 0;
        int lastX = (row == endRow) ? range.endX : c.cols - 1;
        firstX = std::clamp(firstX, 0, c.cols - 1);
        lastX = std::clamp(lastX, 0, c.cols - 1);

        // padMissing keeps the blank tail a stored history line dropped, so a
        // soft-wrap seam inside the selection is byte-identical to toUtf8().
        appendAbsRowText(c, row, firstX, lastX + 1, &logical, true);

        // absRowContinuesPrevious() also keeps the alternate screen's first
        // live row from gluing onto the primary history's last line: the two
        // buffers never form one logical line.
        const bool continues =
            row < endRow && absRowContinuesPrevious(c, row + 1);
        if (!continues) {
            trimTrailingSpaces(logical);
            out += logical;
            if (row < endRow) out.push_back('\n');
            logical.clear();
        }
    }
    return out;
}

uint64_t VTermEngine::evictedLines() const { return impl_->evictedLines; }

// Appends the displayed cells of one absolute row to the search line. History
// lines drop their trailing blanks; a row that continues on the next row is
// full-width by definition (the soft-wrap seam keeps its blanks), so its tail
// is padded back. A row that ends a logical line keeps the stored width, which
// preserves the single-row search behaviour.
void appendSearchRow(const Core& c, int absRow, bool continues,
                     SearchLine* line) {
    line->beginRow(absRow);
    const int historyCount = static_cast<int>(c.history.size());
    if (absRow < historyCount) {
        const HistoryLine& stored = c.history[static_cast<size_t>(absRow)];
        const int storedCount = static_cast<int>(stored.cellCount);
        const int count = continues ? c.cols : std::min(storedCount, c.cols);
        HistoryCursor cursor(stored);
        HistoryCell cell;
        bool hasCell = cursor.next(&cell);
        for (int x = 0; x < count; ++x) {
            if (x < storedCount) {
                if (!hasCell) {
                    line->append(blankCell(), x);
                    continue;
                }
                const int width = cell.kind == kHistoryWidth2
                                      ? 2
                                      : (cell.kind == kHistoryWidth1 ? 1 : 0);
                line->append(cell.cp, x, width);
                hasCell = cursor.next(&cell);
            } else {
                line->append(blankCell(), x);
            }
        }
        return;
    }
    const int gridY = absRow - historyCount;
    for (int x = 0; x < c.cols; ++x) {
        VTermScreenCell vc{};
        if (vterm_screen_get_cell(c.screen, VTermPos{.row = gridY, .col = x},
                                  &vc)) {
            line->append(cellFromVTerm(vc), x);
        } else {
            line->append(blankCell(), x);
        }
    }
}

// Searches one materialised logical line and reports each hit in absolute
// row/column space. Overlapping occurrences count: "aa" matches twice in
// "aaa".
void searchLogicalLine(const SearchLine& line,
                       const std::vector<uint32_t>& needle,
                       std::vector<SearchMatch>* matches) {
    const size_t lineLen = line.cps.size();
    const size_t needleLen = needle.size();
    if (needleLen == 0 || needleLen > lineLen) return;

    for (size_t i = 0; i + needleLen <= lineLen; ++i) {
        bool found = true;
        for (size_t j = 0; j < needleLen; ++j) {
            if (foldAscii(line.cps[i + j]) != foldAscii(needle[j])) {
                found = false;
                break;
            }
        }
        if (!found) continue;

        SearchMatch match;
        match.row = line.segmentAt(i).row;
        match.startCol = line.startCols[i];
        match.endRow = line.segmentAt(i + needleLen - 1).row;
        match.endCol = line.endCols[i + needleLen - 1];
        matches->push_back(match);
        if (matches->size() >= kMaxSearchMatches) return;
    }
}

std::vector<SearchMatch> VTermEngine::search(std::string_view query) const {
    std::vector<SearchMatch> matches;
    const Core& c = *impl_;
    if (!c.screen || c.cols <= 0 || query.empty()) return matches;

    const std::vector<uint32_t> needle = decodeQuery(query);
    if (needle.empty()) return matches;

    const int totalRows = static_cast<int>(c.history.size()) + c.rows;
    SearchLine line;

    // Rows joined by a soft wrap form one logical line: the continuation flag
    // lives on the row that was wrapped to, so a row is continued while the
    // next row is marked. A hard line break (or the last row) ends the line.
    // absRowContinuesPrevious() also keeps the alternate screen's grid, a
    // different buffer, from continuing the primary screen's last history line.
    for (int absRow = 0; absRow < totalRows; ++absRow) {
        const bool continues = absRow + 1 < totalRows &&
                               absRowContinuesPrevious(c, absRow + 1);
        appendSearchRow(c, absRow, continues, &line);
        if (continues) continue;
        searchLogicalLine(line, needle, &matches);
        if (matches.size() >= kMaxSearchMatches) return matches;
        line.clear();
    }
    return matches;
}

void VTermEngine::revealRow(int absoluteRow) {
    Core& c = *impl_;
    if (!c.vt || c.rows <= 0 || c.modes.altScreen) return;

    const int historyCount = static_cast<int>(c.history.size());
    const int lastRow = historyCount + c.rows - 1;
    if (lastRow < 0) return;
    const int row = std::clamp(absoluteRow, 0, lastRow);

    // Viewport top in absolute rows. Centring leaves rows/2 lines above the
    // target where the scrollback has them; near either end the clamp keeps
    // the live screen anchored to the bottom/history top.
    int top = row - c.rows / 2;
    top = std::clamp(top, 0, historyCount);
    const int target = historyCount - top;

    // Reuse scrollUp/scrollDown so row damage, generation and the scroll
    // bookkeeping stay in one place.
    if (target > c.scrollOffset) {
        scrollUp(target - c.scrollOffset);
    } else if (target < c.scrollOffset) {
        scrollDown(c.scrollOffset - target);
    }
}

std::span<const CommandMark> VTermEngine::commandMarks() const {
    return impl_->marks;
}

std::string VTermEngine::commandInputText(int anchorRow) const {
    const Core& c = *impl_;
    std::string out;
    if (!c.state || c.cols <= 0) return out;

    // Locate the command the way pairRailCommands() pairs the stream: a C
    // cluster anchored on the nearest A, then this round's B and C. Real
    // shells often run two emitter hooks side by side, and the other hook
    // re-issues A and reports the *previous* command's D between our A and
    // the round's B -- so the scan tolerates both and takes the first B and
    // the first C after it. A stream that never recorded a B (integration
    // gap) degrades to the anchor row alone.
    const CommandMark* start = nullptr;
    const CommandMark* promptEnd = nullptr;
    const CommandMark* commandStart = nullptr;
    for (const CommandMark& mark : c.marks) {
        if (start == nullptr) {
            if (mark.event == MarkEvent::PromptStart &&
                mark.row == anchorRow) {
                start = &mark;
            }
            continue;
        }
        if (promptEnd == nullptr) {
            if (mark.event == MarkEvent::PromptEnd) promptEnd = &mark;
        } else if (mark.event == MarkEvent::CommandStart) {
            commandStart = &mark;
            break;
        }
    }
    if (start == nullptr || promptEnd == nullptr) return out;

    // The typed input starts where the cursor stood when B arrived (the
    // prompt decoration shares the row but ends before that column) and ends
    // where the cursor stood when C arrived. A C at column 0 means the Enter
    // the user pressed was already echoed, so the input ends on the row
    // above; otherwise C still sits on the input and its column cuts the
    // last row. A missing C (a partial integration) degrades to the B row.
    const int firstRow = promptEnd->row;
    int lastRow = firstRow;
    int endCol = c.cols;
    if (commandStart != nullptr) {
        if (commandStart->col != 0) {
            lastRow = commandStart->row;
            endCol = commandStart->col;
        } else if (commandStart->row > firstRow) {
            lastRow = commandStart->row - 1;
        }
        lastRow = std::max(lastRow, firstRow);
    }
    lastRow = std::min(lastRow, firstRow + kMaxCommandInputRows - 1);

    // Walk the rows like toUtf8() walks a selection: soft-wrapped rows join
    // into one logical line (trailing blanks trimmed at its end), explicit
    // breaks join with '\n'. A trailing newline belongs to the Enter the
    // user pressed, not to the command text.
    const int startCol = std::clamp(promptEnd->col, 0, c.cols - 1);
    std::string logical;
    for (int absRow = firstRow; absRow <= lastRow; ++absRow) {
        const int from = absRow == firstRow ? startCol : 0;
        const int to =
            absRow == lastRow ? std::clamp(endCol, 0, c.cols) : c.cols;
        appendAbsRowText(c, absRow, from, to, &logical);
        const bool continues =
            absRow < lastRow && absRowWrapped(c, absRow + 1);
        if (!continues) {
            trimTrailingSpaces(logical);
            out += logical;
            if (absRow < lastRow) out.push_back('\n');
            logical.clear();
        }
    }
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

std::string VTermEngine::commandOutputText(int anchorRow) const {
    const Core& c = *impl_;
    std::string out;
    if (!c.state || c.cols <= 0) return out;

    // Locate the command with the same C-cluster pairing pairRailCommands()
    // uses: the first A at `anchorRow`, then the first C after it. Only the
    // first D after C closes the command; a foreign D between A and C (the
    // double-emitter stream) belongs to the previous command and must not cut
    // this output. A prompt start before any D bounds a command whose D was
    // lost. B is not required -- a partial integration can still preview the
    // output.
    const CommandMark* start = nullptr;
    const CommandMark* commandStart = nullptr;
    const CommandMark* commandDone = nullptr;
    const CommandMark* nextPrompt = nullptr;
    for (const CommandMark& mark : c.marks) {
        if (start == nullptr) {
            if (mark.event == MarkEvent::PromptStart &&
                mark.row == anchorRow) {
                start = &mark;
            }
            continue;
        }
        if (commandStart == nullptr) {
            if (mark.event == MarkEvent::CommandStart) commandStart = &mark;
            continue;
        }
        if (mark.event == MarkEvent::CommandDone) {
            commandDone = &mark;
            break;
        }
        if (mark.event == MarkEvent::PromptStart) {
            nextPrompt = &mark;
            break;
        }
    }
    if (start == nullptr || commandStart == nullptr) return out;

    // The echoed input ends where the command starts. C at column 0 means
    // the Enter was already echoed and the output begins on C's row; a C
    // still sitting on the input row pushes the output one row down.
    const int historyCount = static_cast<int>(c.history.size());
    const int maxAbsRow = historyCount + c.rows;  // exclusive
    const int firstRow = std::clamp(
        commandStart->row + (commandStart->col != 0 ? 1 : 0), 0,
        maxAbsRow - 1);
    int lastRow = maxAbsRow - 1;
    int lastCol = c.cols;
    if (commandDone != nullptr) {
        if (commandDone->col > 0) {
            // The command left the cursor on its last output row (no
            // trailing newline): that row is part of the output up to the
            // prompt's first column.
            lastRow = std::clamp(commandDone->row, 0, maxAbsRow - 1);
            lastCol = std::clamp(commandDone->col, 0, c.cols);
        } else {
            lastRow = commandDone->row - 1;
        }
    } else if (nextPrompt != nullptr) {
        lastRow = nextPrompt->row - 1;
    }
    lastRow = std::clamp(lastRow, -1, maxAbsRow - 1);
    if (firstRow > lastRow) return out;

    // Read the output's tail only: the preview shows the last few logical
    // lines. Start at a soft-wrap group's first row so a partial leading
    // line never leaks into the preview.
    int scanFirst = std::max(firstRow, lastRow - kMaxCommandOutputRows + 1);
    while (scanFirst > firstRow && absRowWrapped(c, scanFirst)) --scanFirst;

    // Assemble logical lines the way commandInputText() does: wrapped rows
    // glue into one line, explicit breaks join with '\n', and trailing blank
    // padding falls away. Empty logical lines inside the output stay (they
    // are real separation); the caller drops them when taking the tail.
    std::string logical;
    for (int absRow = scanFirst; absRow <= lastRow; ++absRow) {
        const int to =
            absRow == lastRow ? std::clamp(lastCol, 0, c.cols) : c.cols;
        appendAbsRowText(c, absRow, 0, to, &logical);
        const bool continues =
            absRow < lastRow && absRowWrapped(c, absRow + 1);
        if (!continues) {
            trimTrailingSpaces(logical);
            out += logical;
            if (absRow < lastRow) out.push_back('\n');
            logical.clear();
        }
    }
    while (!out.empty() && out.back() == '\n') out.pop_back();
    return out;
}

std::optional<HyperlinkSpan> VTermEngine::hyperlinkAt(int x, int y) const {
    const Core& c = *impl_;
    if (!c.vt || x < 0 || y < 0 || x >= c.cols || y >= c.rows) {
        return std::nullopt;
    }
    // Display rows are viewport-relative; links are anchored in the absolute
    // row space shared with search matches and command marks.
    const int absRow = static_cast<int>(c.history.size()) - c.scrollOffset + y;
    // Newest first: opening a link inside an earlier one ends the earlier one
    // at the cursor, but a stale overlap may still exist after a cursor move.
    for (size_t i = c.hyperlinks.size(); i-- > 0;) {
        const Hyperlink& link = c.hyperlinks[i];
        if (!link.contains(absRow, x)) continue;

        const int startCol =
            std::clamp(link.startRow == absRow ? link.startCol : 0, 0, c.cols);
        const int endCol = std::clamp(
            link.endRow == absRow ? link.endCol : c.cols, 0, c.cols);
        if (endCol <= startCol) continue;
        return HyperlinkSpan{startCol, endCol - 1, link.uri};
    }
    return std::nullopt;
}

bool VTermEngine::rowDirty(int y) const {
    const Core& c = *impl_;
    if (y < 0 || y >= c.rows) return false;
    return c.rowDirty[static_cast<size_t>(y)] != 0;
}

bool VTermEngine::anyDirty() const {
    for (uint8_t dirty : impl_->rowDirty) {
        if (dirty) return true;
    }
    return false;
}

void VTermEngine::clearDamage() {
    std::fill(impl_->rowDirty.begin(), impl_->rowDirty.end(), uint8_t{0});
}

void VTermEngine::markAllDirty() {
    std::fill(impl_->rowDirty.begin(), impl_->rowDirty.end(), uint8_t{1});
}

uint64_t VTermEngine::damageGeneration() const {
    return impl_->generation;
}

}  // namespace pt
