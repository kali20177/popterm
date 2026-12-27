// Marker rail presentation math: command pairing, the visibility predicate
// and the anchor -> dash layout.
//
// Pure integer math and pure pairing over CommandMark spans, with no SDL and
// no engine dependency (same seam as core/Scrollbar): App builds the overlay
// from engine state each frame, the painter only draws it, and the headless
// tests agree on one definition. Conventions: marks and anchors use the
// absolute-row space shared with SearchMatch::row (row 0 is the oldest
// scrollback line); a scroll offset counts lines scrolled up from the live
// screen, so offset 0 is the live view and offset historyLines() the oldest
// line.
#pragma once

#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/CommandMark.h"
#include "core/Locale.h"
#include "core/Types.h"

namespace pt {

// Dash height in pixels. The grid painter strokes underlines 2 px at standard
// cell heights (GridPainter: thickness = cellH >= 20 ? 2 : 1); the rail keeps
// that 2 px stroke as a fixed chrome height, independent of the command's
// output volume.
inline constexpr int kRailDashHeightPx = 2;

// Visible strip width. The rail is a fixed-pitch command list, not a
// proportional ruler: each command owns one row of kRailPitchPx and one
// right-aligned mark.
inline constexpr int kRailWidthPx = 20;

// One command row in the ladder. Ten pixels is the reference turn
// navigator's fixed pitch; rows never stretch with the session, so two
// commands always sit 10 px apart at the vertical centre instead of at the
// ends of the track.
inline constexpr int kRailPitchPx = 10;

// Padding above the first row and below the last one, so the ladder reads as
// a list rather than hugging the frame's edges.
inline constexpr int kRailInsetPx = 6;

// Horizontal mark widths: every command shares the same resting width;
// hovering one expands it into the whole lane. Failure, running and current
// state change only the colour, never the length, so the ladder reads as a
// uniform list until the pointer picks a row.
inline constexpr int kRailMarkWidthPx = 12;
inline constexpr int kRailMarkHoverWidthPx = 20;

// Hover growth eases exponentially towards its target. The time constant is
// short enough to feel responsive while still smoothing the transition;
// values snap to the target once within kRailHoverSnap so the animation can
// settle (and App can stop repainting).
inline constexpr float kRailHoverTauMs = 38.0f;
inline constexpr float kRailHoverSnap = 0.01f;

// The width in window points for a dash's hover progress in [0, 1].
float railDashWidth(float hoverT);

// The visible ladder window is capped so a command-dense session does not
// become a full-height ruler. Beyond this the rail scrolls internally
// (wheel over its hot zone) while the active command is auto-centred. The
// cap mirrors the reference: min(track height - 64 px, 420 px).
inline constexpr int kRailMaxFrameHeightPx = 420;
inline constexpr int kRailFrameEndMarginPx = 64;

// Hover/click hot zone: the frame wraps with this much slop into the last
// column on the left (under one cell, so a click aimed at the
// second-to-last column never lands on the rail). Vertically the hot zone is
// the centred frame, not the whole track.
inline constexpr int kRailHotSlopPx = 6;

// One displayed command: a PromptStart anchor paired with its exit status.
// A command that has not recorded its CommandDone yet is still running and
// carries no exit code.
struct RailCommand {
    int row = 0;        // PromptStart anchor, absolute-row space
    int exitCode = 0;   // meaningful only when done
    bool done = false;  // false = still running
};

// Pairs a mark stream (ascending by row, per ScreenView::commandMarks()) into
// one RailCommand per PromptStart. Each prompt pairs with the first
// CommandDone that follows it and precedes the next PromptStart; marks before
// the first prompt (a replayed leading D, stray B/C) pair with nothing and
// are dropped.
std::vector<RailCommand> pairRailCommands(std::span<const CommandMark> marks);

// Same pairing into caller-owned storage, so a per-frame rebuild reuses the
// vector capacity instead of allocating a new command list.
void pairRailCommandsInto(std::span<const CommandMark> marks,
                          std::vector<RailCommand>& out);

// Visibility predicate: the rail shows only outside the alternate screen
// (marks are recorded there but the rail hides), only when the scrollable
// history exceeds one viewport (below that a rail adds nothing worth a
// chrome strip, per the spec's 条件式浮现), only when the shell integration
// produced at least two command anchors (a one-row ladder is not a
// navigator), only when the pane is wide enough for the rail next to its text
// grid and only while the user has not turned rail.show off.
// A split pane narrower than kRailMinPaneCols hides the rail: a 20-column
// pane should keep its text width, and the ladder is not worth the strip. The
// pane's right chrome lane is reserved either way, so hiding the rail never
// reflows the grid or covers cells.
inline constexpr int kRailMinPaneCols = 30;
bool railVisible(bool altScreen, int historyLines, int viewportRows,
                 int commandCount, int paneCols, bool railShow);

// One visible ladder row. `rect` is the row's hit area in window points
// (one lane width by kRailPitchPx); the painter draws the 2 px mark
// right-aligned inside it. `index` is the command's position in the full
// command list, so hover identity survives layout/scroll changes.
struct RailDash {
    Rect rect;
    int index = 0;      // position in the full command list
    int anchorRow = 0;  // PromptStart row, absolute-row space
    int exitCode = 0;   // meaningful only when done
    bool done = false;  // false = still running
    bool current = false;  // the command at/above the viewport top
    // Hover growth in [0, 1] from RailHoverAnimation. App writes it every
    // frame; the painter turns it into width and a matching alpha lift.
    float hoverT = 0.0f;
};

// Frame-layer description of the rail. App fills it from the engine state;
// the painter only draws it. An empty frame, an empty dash list or fewer
// than two commands means "hidden".
struct MarkerRailOverlay {
    Rect track;  // the lane: own column left of the scrollbar
    // The visible ladder window, centred in the track. Shorter than the
    // track when the list fits; capped when it does not.
    Rect frame;
    std::vector<RailDash> dashes;  // rows fully inside `frame`, ascending
    int contentHeight = 0;         // full ladder height in pixels
    int scrollPx = 0;              // ladder scroll inside `frame`
    int maxScrollPx = 0;           // contentHeight - frame.h, clamped >= 0
    int activeAnchorRow = 0;       // the current command's PromptStart row
    // Scrollable depth the jump offsets clamp against (railJumpOffset).
    // Only the input side reads it; the painter ignores it.
    int historyLines = 0;
    // Index into `dashes` of the hovered dash, or -1. App resolves it from
    // InputRouter's command index for the hover preview; the painter reads
    // each dash's animated hoverT instead of this slot.
    int hoveredDash = -1;

    bool visible() const {
        return track.w > 0 && track.h > 0 && frame.w > 0 && frame.h > 0 &&
               !dashes.empty();
    }
};

// The chrome area around a track rect that owns the pointer while the rail
// is visible (see the kRailHot* constants). No visibility judgement: callers
// that only hold the track rect (App's cheap geometry guard) check that
// themselves.
Rect railHotZone(Rect track);

// The chrome area around the centred ladder frame that owns the pointer
// while the rail is visible (see the kRailHot* constants). Empty for a
// hidden overlay.
Rect railHotZone(const MarkerRailOverlay& rail);

// The ladder row under the window point, or -1: any x inside the hot zone
// hits, and y lands anywhere in a row's kRailPitchPx height. Ascending scan.
int railDashAt(const MarkerRailOverlay& rail, float x, float y);

// Click-jump target for a dash anchor: clamp(historyLines - anchorRow, 0,
// historyLines) puts the mark's row at the viewport top. The oldest anchor
// maps to the full depth, an anchor at or past the history end (a live
// prompt) to the live view.
int railJumpOffset(const MarkerRailOverlay& rail, int anchorRow);

// Index of the command the viewport is reading: the last command anchored at
// or above `currentRow`, clamped to the oldest when the viewport sits above
// every anchor (the same ends-clamp the scrollbar thumb uses). Returns 0 for
// an empty span.
int railActiveIndex(std::span<const RailCommand> commands, int currentRow);

// PromptStart row of `railActiveIndex`'s command, 0 for an empty span. App
// uses it to decide whether a manual rail scroll still belongs to the
// command the user was looking at.
int railActiveAnchor(std::span<const RailCommand> commands, int currentRow);

// Lays the commands out as a fixed-pitch ladder: one row per command,
// kRailPitchPx apart, inset by kRailInsetPx at both ends, centred vertically
// in `track`. When the ladder is taller than the capped frame it becomes a
// scrollable window (`scrollPx` >= 0 overrides the auto-centring of the
// active command, which is what wheel-over-rail passes; -1 lets the active
// command centre itself). Only rows fully inside the frame are returned.
// The overlay carries the frame, content/scroll extents and the active
// anchor so App can drive the wheel and the tooltip. Fewer than two
// commands returns an empty overlay.
MarkerRailOverlay layoutMarkerRail(Rect track, int currentRow,
                                   std::span<const RailCommand> commands,
                                   int scrollPx = -1);

// Same layout into caller-owned storage. `dashes` keeps its vector capacity
// across calls; all other fields are reset first.
void layoutMarkerRailInto(MarkerRailOverlay& out, Rect track, int currentRow,
                          std::span<const RailCommand> commands,
                          int scrollPx = -1);

// ---------------------------------------------------------------------------
// Hover growth animation
// ---------------------------------------------------------------------------

// Animates the hover growth of individual dashes, keyed by full command
// index (the identity InputRouter::railHoveredCommand() reports). The
// hovered command eases towards 1 while every other command eases towards 0,
// so moving between rows grows the new mark while the old one shrinks.
// Time comes from the caller and the step is frame-rate independent and
// reversal-safe; headless tests drive it with exact timestamps.
class RailHoverAnimation {
public:
    // Advances to `nowMs` with `hovered` as the command under the pointer
    // (-1 for none). Returns true while any value changed (including the
    // first frame of a retarget); callers keep repainting while true.
    bool advance(uint64_t nowMs, int hovered);
    // Current growth in [0, 1] for one command index; unknown indices are 0.
    float value(int commandIndex) const;
    // True while any stored value is still moving towards its target.
    bool animating() const;
    void reset();

private:
    struct Entry {
        float value = 0.0f;
        bool target = false;
    };
    std::map<int, Entry> entries_;
    int hovered_ = -1;
    uint64_t lastMs_ = 0;
    bool hasLast_ = false;
};

// ---------------------------------------------------------------------------
// Hover preview: the tooltip panel one hovered dash floats up.
// ---------------------------------------------------------------------------

// How much of a command the tooltip shows: one command line, then at most
// three output lines, all folded to at most 60 cells. The budgets mirror the
// reference card (one prompt line, up to three response lines) and are hard
// chrome values like the rail width, not config keys. The command line's
// prompt prefix counts against the 60-cell budget.
inline constexpr int kRailTooltipMaxCommandLines = 1;
inline constexpr int kRailTooltipMaxOutputLines = 3;
inline constexpr int kRailTooltipMaxCols = 60;

// Prompt-like prefix on the preview's command line: a shell-style "~ " marker
// that separates shell input from the dimmer, smaller output block below it.
// The marker is ASCII, so its byte length is its cell width.
inline constexpr std::string_view kRailTooltipCommandPrefix = "~ ";
inline constexpr int kRailTooltipCommandPrefixCells = 2;

// Panel paddings shared by App's sizing and the painter's layout, so the
// text block and its panel can never drift apart: two kRailTooltipPaddingPx
// borders around a text block of one line height (that line's cell height +
// kRailTooltipLineGapPx) per line, minus the trailing gap. Output lines use
// the smaller derived text size, so their cell height is shorter than the
// command and status lines'.
inline constexpr int kRailTooltipPaddingPx = 8;
inline constexpr int kRailTooltipLineGapPx = 4;
// Gap between the anchor point and the panel, also used when the panel
// flips above the anchor near the bottom edge.
inline constexpr int kRailTooltipGapPx = 6;

// The tooltip's status line for one finished command: the localized success
// spelling ("✓ 成功" with the UI language's word carried next to the symbol)
// for exit 0, "✗ exit N" for a non-zero exit. A command whose CommandDone
// has not arrived gets no status line at all (the tooltip shows the command
// text alone), so there is deliberately no running spelling -- callers omit
// the line.
std::string railStatusText(int exitCode, UiLanguage language);

// Folds UTF-8 command text (the extraction's lines) to at most `maxLines`
// visual lines of at most `maxCols` cells each. Widths are grid cells --
// codepointCellWidth(), the same measure tabTextWidth and the label painters
// use, so the fold's cell budget is exact at draw time. A base codepoint and
// the zero-width codepoints after it (combining marks, ZWJ) are one
// unbreakable unit; '\n' forces a break and is otherwise dropped; line tails
// never keep blank padding. Content past the line budget ellipsizes the last
// line with a one-cell U+2026 after the cells that still fit. Empty input
// folds to no lines (the tooltip then shows the status alone).
std::vector<std::string> foldCommandText(std::string_view text, int maxCols,
                                         int maxLines);

// Folds the typed command to the preview's single command line and prepends
// the prompt marker. The marker always fits: the command text gets the
// remaining cells and ellipsizes on overflow. Empty or blank input yields an
// empty string (a status-only card has no command line and no bare marker).
std::string railTooltipCommandLine(std::string_view commandText);

// Returns the last `maxLines` non-empty lines of `text`, joined by '\n' --
// the output tail the hover preview shows. Empty logical lines are dropped
// (they are separation, not information, and would eat the preview budget);
// maxLines <= 0 yields an empty string.
std::string tailCommandLines(std::string_view text, int maxLines);

// Places the hover preview left of the `anchor` row and fully inside the
// window: right-aligned against the rail lane, vertically centred on the
// row, flipped above the anchor when centring would cross the bottom edge,
// clamped to the top when centring would cross the top, and pinned to the
// window origin when the panel is larger than the window (the painter clips
// the overflow). The rail sits on the right edge, so the card opens leftwards
// over the terminal instead of covering the lane. Degenerate inputs
// (non-positive window or panel) produce an empty rect.
Rect railTooltipRect(Rect anchor, int panelW, int panelH, int windowW,
                     int windowH);

// Frame-layer description of the hover preview. App builds it from the
// hovered dash and the extracted command/output text each frame (marks,
// text and layout can all change under the pointer); the painter only draws
// it. `lines` holds the folded command text with its prompt prefix, then the
// output snippet, then the status line at `statusIndex` when the command has
// finished. `[outputBegin, outputEnd)` is the output range the painter draws
// in the smaller output text size and dims (empty when the command produced
// no output); a still-running command has no status line, so `statusIndex` is
// -1; `statusDone`/`statusExit` let the painter colour the status the way the
// dash is coloured. An empty line list or an empty rect means "hidden".
struct RailTooltip {
    Rect rect;                       // panel rect, window points
    std::vector<std::string> lines;  // command, output, status
    int outputBegin = 0;             // first output line, 0 when none
    int outputEnd = 0;               // one past the last output line
    int statusIndex = -1;            // index of the status line, -1 = none
    bool statusDone = false;         // RailDash state, for the status colour
    int statusExit = 0;

    bool visible() const {
        return rect.w > 0 && rect.h > 0 && !lines.empty() &&
               statusIndex < static_cast<int>(lines.size());
    }
};

// True when line `index` of the preview is part of the output snippet. Those
// lines wear the smaller output text size and the dim palette; the command
// line(s) before outputBegin and the status line at/after outputEnd keep the
// normal size.
bool railTooltipLineIsOutput(const RailTooltip& tooltip, int index);

}  // namespace pt
