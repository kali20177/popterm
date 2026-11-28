// Read-only view of a terminal screen.
//
// Phase 1 is backed by libvterm's VTermScreen; phase 2 will swap in the compact
// 16-byte-cell screen described in the design doc. The renderer must only ever
// depend on this interface, so the swap is a one-file change.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/CommandMark.h"
#include "core/Hyperlink.h"
#include "core/Types.h"
#include "term/Graphics.h"

namespace pt {

// Upper bound on the matches one search may return. A pathological query on a
// huge scrollback must not allocate without limit; the scan stops when the
// bound is reached.
inline constexpr std::size_t kMaxSearchMatches = 10000;

// One match found by ScreenView::search().
//
// `row`/`endRow` are absolute rows: 0 is the oldest scrollback line and
// historyLines()..historyLines()+rows()-1 are the live grid rows. A match can
// cross a soft wrap, so it starts on `row` and ends on `endRow` inclusively;
// a single-row match has endRow == row. The columns are inclusive cell columns
// inside their row. On `row` the match starts at `startCol`; on `endRow` it
// ends at `endCol`, which includes the right half of a wide (CJK) cell.
struct SearchMatch {
    int row = 0;
    int startCol = 0;
    int endRow = 0;
    int endCol = 0;
};

class ScreenView {
public:
    virtual ~ScreenView() = default;

    virtual int cols() const = 0;
    virtual int rows() const = 0;

    // Returns the displayed cell at (x, y). The scroll offset is already
    // applied: y == 0 is the top row of the current viewport, not necessarily
    // the live screen. Out-of-range returns a blank valid cell.
    virtual Cell cell(int x, int y) const = 0;

    // Grapheme cluster of the displayed cell at (x, y): the base codepoint
    // followed by the combining marks / ZWJ codepoints the backend stored with
    // it, exactly as libvterm's VTermScreenCell::chars[] holds them. Empty for
    // the common case (a cell that carries only its base codepoint), for a
    // wide-cell right half and out of range.
    //
    // cell().cp stays the base codepoint, so search, selection and URL
    // detection keep working unchanged; only the renderer needs the full
    // cluster. The span points into backend storage and is valid until the
    // next engine mutation.
    //
    // The default returns {} so a backend without cluster storage stays valid;
    // the renderer then draws the base codepoint alone.
    virtual std::span<const uint32_t> cellCluster(int /*x*/, int /*y*/) const {
        return {};
    }

    // Returns the displayed row y as a contiguous span of exactly cols()
    // cells. Out-of-range rows return an empty span. The span is valid until
    // the next row()/cell() call or engine mutation (feed, resize, scroll);
    // callers consume it immediately and must not retain it.
    //
    // The default returns {} so a backend without row storage stays valid;
    // callers must then fall back to per-cell cell(). A backend that returns a
    // non-empty span is declaring its size is exactly cols().
    //
    // Note: std::mdspan is deliberately not used here. libvterm exposes cells
    // only through vterm_screen_get_cell() and has no contiguous 2D cell
    // storage, so a 2D view could only be produced by materialising the whole
    // screen on every call -- more copying, not fewer checks. The row span is
    // the narrowest view that actually removes the per-cell bounds checks.
    virtual std::span<const Cell> row(int /*y*/) const { return {}; }

    // Kitty/sixel graphics. Placements are in viewport cell coordinates (see
    // GraphicPlacement) and `graphic()` returns the RGBA pixels for an image
    // id, or nullptr once it has been deleted. Both default to empty so a
    // backend without graphics support stays valid; the renderer simply draws
    // nothing.
    virtual std::span<const GraphicPlacement> graphics() const { return {}; }
    virtual const GraphicImage* graphic(uint32_t /*id*/) const {
        return nullptr;
    }

    // Identifies the engine instance that owns this screen's graphics. Engines
    // assign a fresh process-wide unique value on construction, so a cache
    // keyed on the screen pointer can tell "the same engine" from "a new engine
    // allocated at a reused address": a closed tab's ids and image serials
    // restart, and stale pixels must not survive the address reuse. The
    // default 0 is a stable value for backends without graphics lifetime.
    virtual uint64_t graphicsEpoch() const { return 0; }

    virtual CursorState cursor() const = 0;

    // Scrollback viewport. scrollOffset() counts lines scrolled up from the
    // live screen; 0 means the live view. Implementations clamp to history.
    virtual int historyLines() const = 0;
    virtual int scrollOffset() const = 0;
    virtual void scrollUp(int lines) = 0;
    virtual void scrollDown(int lines) = 0;
    virtual void scrollToBottom() = 0;

    // Sets the viewport directly. Implementations clamp to
    // [0, historyLines()] (the alternate screen has no scrollback view) and
    // keep their damage/generation bookkeeping for the scroll. The default
    // expresses the jump as scrollUp/scrollDown deltas, so a backend only
    // needs to override it when it can move the viewport in one step.
    virtual void setScrollOffset(int offset) {
        const int current = scrollOffset();
        if (offset > current) {
            scrollUp(offset - current);
        } else if (offset < current) {
            scrollDown(current - offset);
        }
    }

    // True when displayed row y is a soft-wrap continuation of row y - 1.
    virtual bool rowWrapped(int y) const = 0;

    // Absolute-row variants. These use the SearchMatch row space (0 is the
    // oldest scrollback line, historyLines().. are the live grid), so a
    // caller can address text outside the current viewport. The default
    // implementations keep backends without scrollback support valid.
    virtual bool rowWrappedAbsolute(int /*absoluteRow*/) const { return false; }

    // Inclusive bounds of the logical line containing `absoluteRow`. Rows
    // joined by a soft wrap share one line; a hard line break (or the
    // buffer boundary on the alternate screen) starts a new one. The default
    // treats the row as its own line.
    virtual std::pair<int, int> logicalLineBounds(int absoluteRow) const {
        return {absoluteRow, absoluteRow};
    }

    // Text in display coordinates, inclusive. Rows joined by a soft wrap are
    // concatenated without a newline; trailing blanks are trimmed per logical
    // line. Wide-cell right halves are skipped.
    virtual std::string toUtf8(int x0, int y0, int x1, int y1) const = 0;

    // Text over an absolute-row interval, inclusive, with the same soft-wrap,
    // hard-break and trailing-blank rules as toUtf8(). Rows outside
    // [0, historyLines()+rows()-1] are clamped. Because the range is absolute
    // it can span the scrollback and the live grid (or several screens), which
    // is what copying a selection v2 needs.
    virtual std::string toUtf8Absolute(int /*x0*/, int /*row0*/, int /*x1*/,
                                       int /*row1*/) const {
        return {};
    }

    // Monotonic count of scrollback rows dropped from the front of history
    // since the engine was created or last initialised. Absolute rows shift
    // down by the increase, so App can keep an absolute selection anchored
    // without guessing from historyLines() (which stops changing once the
    // byte budget is full). The default 0 means the backend never evicts.
    virtual uint64_t evictedLines() const { return 0; }

    // Finds `query` in the scrollback and the live grid. Matching runs over
    // logical lines: rows joined by a soft wrap are concatenated without a
    // separator (trailing blanks at the seam stay in), while a hard line break
    // starts a new line. ASCII letters compare case-insensitively; every other
    // codepoint compares exactly. Matches are returned top-to-bottom,
    // left-to-right, capped at kMaxSearchMatches. An empty query (or a backend
    // without cell storage) returns no matches.
    //
    // Rows use the same absolute coordinate space as SearchMatch::row, so a
    // caller can map a result's start to a display row with
    // displayRow = match.row - (historyLines() - scrollOffset()).
    virtual std::vector<SearchMatch> search(std::string_view /*query*/) const {
        return {};
    }

    // Scrolls so `absoluteRow` is visible, centred when the scrollback can
    // supply enough lines above it. Out-of-range rows are clamped to
    // [0, historyLines() + rows() - 1]; the resulting scroll offset is clamped
    // to [0, historyLines()]. Implementations keep their damage/generation
    // bookkeeping for the scroll. The alternate screen has no scrollback view,
    // so it ignores the request.
    virtual void revealRow(int /*absoluteRow*/) {}

    // OSC 133 shell-integration marks, one per recorded command boundary
    // event, ascending by row. Rows use the same absolute coordinate space as
    // SearchMatch::row; see CommandMark for the row contract. The display
    // layer anchors a command on its PromptStart marks and gates on
    // modes().altScreen. The span is valid until the next engine mutation
    // (feed, resize, scroll, scrollback limit change); callers consume it
    // immediately and must not retain it. The default returns {} so a backend
    // without shell-integration support stays valid.
    virtual std::span<const CommandMark> commandMarks() const { return {}; }

    // Text of the command the user typed for one shell-integration command,
    // addressed by its PromptStart anchor row (RailCommand::row / a dash's
    // anchorRow): the screen rows the echoed input occupies between the
    // command's PromptEnd (B) and CommandStart (C) marks. The prompt
    // decoration is excluded by construction -- B records the cursor column
    // the input starts at -- soft-wrapped rows glue back into one line and
    // rows the input broke explicitly join with '\n'. Trailing blanks are
    // trimmed. Returns "" for an unknown anchor, a command whose B mark is
    // missing, or an empty input. Unlike the span accessors the result is an
    // owned string, so it stays valid across engine mutations.
    virtual std::string commandInputText(int anchorRow) const { return {}; }

    // OSC 8 hyperlink covering the displayed cell at (x, y), or nullopt.
    // Coordinates are display coordinates like cell(): y == 0 is the top row
    // of the viewport and the scroll offset is already applied. The returned
    // span covers this display row only, so a link that soft-wraps over
    // several rows underlines just the hovered row. The default returns
    // nullopt, so a backend without hyperlink storage stays valid; only App
    // asks for this, never the renderer.
    virtual std::optional<HyperlinkSpan> hyperlinkAt(int /*x*/,
                                                     int /*y*/) const {
        return std::nullopt;
    }

    // Tail text of one shell-integration command's output, addressed by its
    // PromptStart anchor row: the rows between the command's CommandStart (C)
    // and the first CommandDone (D) after it, or -- when D was lost or the
    // command is still running -- up to the next PromptStart or the live
    // grid's end. Soft-wrapped rows glue back into one logical line, rows the
    // output broke explicitly join with '\n', trailing blanks are trimmed,
    // and the scan is bounded to the output's last 64 rows so a
    // multi-megabyte build log stays cheap to preview. The caller takes the
    // last few logical lines; the returned string is an owned copy and stays
    // valid across engine mutations. Returns "" for an unknown anchor, a
    // command without a C mark, or empty output.
    virtual std::string commandOutputText(int anchorRow) const { return {}; }

    // Row-level damage. A row is dirty when its contents changed since the last
    // clearDamage(). Implementations may be conservative (whole row).
    virtual bool rowDirty(int y) const = 0;
    virtual bool anyDirty() const = 0;
    virtual void clearDamage() = 0;
    virtual void markAllDirty() = 0;

    // Monotonic counter incremented whenever the visible content changes; lets
    // the app decide whether a frame is needed at all.
    virtual uint64_t damageGeneration() const = 0;
};

}  // namespace pt
