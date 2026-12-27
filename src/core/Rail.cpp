#include "core/Rail.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>

namespace pt {
namespace {

// One UTF-8 codepoint for the fold walk. Malformed bytes yield U+FFFD at one
// byte, so a scan always advances (the engine's search decoder follows the
// same convention; each core unit keeps its local decoder, as
// TabBarLayout.cpp does).
struct Decoded {
    uint32_t cp = 0xFFFD;
    size_t len = 1;
};

Decoded decodeUtf8(std::string_view s, size_t i) {
    const auto byte = [&](size_t k) {
        return static_cast<unsigned char>(s[k]);
    };
    Decoded d;
    if (i >= s.size()) return d;
    const unsigned char c = byte(i);
    if (c < 0x80) {
        d.cp = c;
        d.len = 1;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
        d.cp = ((c & 0x1Fu) << 6) | (byte(i + 1) & 0x3Fu);
        d.len = 2;
    } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
        d.cp = ((c & 0x0Fu) << 12) | ((byte(i + 1) & 0x3Fu) << 6) |
               (byte(i + 2) & 0x3Fu);
        d.len = 3;
    } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
        d.cp = ((c & 0x07u) << 18) | ((byte(i + 1) & 0x3Fu) << 12) |
               ((byte(i + 2) & 0x3Fu) << 6) | (byte(i + 3) & 0x3Fu);
        d.len = 4;
    }
    return d;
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

// One grapheme cluster for the fold: the base codepoint plus the zero-width
// codepoints after it (combining marks, ZWJ), matching the grouping the
// label painters draw with. `cells` is the base's cell width, 0 for a lone
// zero-width codepoint (the caller drops it, as drawText does).
struct FoldCluster {
    std::string utf8;
    int cells = 0;
};

FoldCluster foldClusterAt(std::string_view text, size_t i) {
    FoldCluster cluster;
    const Decoded base = decodeUtf8(text, i);
    cluster.cells = codepointCellWidth(base.cp);
    if (cluster.cells <= 0) return cluster;
    appendUtf8(cluster.utf8, base.cp);
    i += base.len;
    while (i < text.size()) {
        // The line break is a boundary, not a zero-width part of the base's
        // cluster: codepointCellWidth() classifies it as a C0 control, which
        // would otherwise glue it onto the previous grapheme.
        if (text[i] == '\n') break;
        const Decoded part = decodeUtf8(text, i);
        if (codepointCellWidth(part.cp) != 0) break;
        appendUtf8(cluster.utf8, part.cp);
        i += part.len;
    }
    return cluster;
}

// Drops trailing blank padding from one folded line.
void trimTrailingSpaces(std::string& s) {
    while (!s.empty() && s.back() == ' ') s.pop_back();
}

// Greedy wrap of `text` (with '\n' forced breaks) into visual lines of at
// most `maxCols` cells. `starts[i]` is the byte offset line i's content
// begins at, so an ellipsizing caller can restart the walk where an
// overflowed line begins. A break forced by '\n' keeps its (possibly empty)
// line; the trailing line is kept only when content remains after trimming.
struct WrapResult {
    std::vector<std::string> lines;
    std::vector<size_t> starts;
};

WrapResult wrapLines(std::string_view text, int maxCols) {
    WrapResult out;
    std::string current;
    int currentCells = 0;
    size_t currentStart = 0;
    // True just after a width wrap: blanks the wrap folded over lead the new
    // line invisibly, so they are skipped until real content begins. (After
    // an explicit '\n' they are content, not wrap overflow.)
    bool atWrap = false;
    auto flush = [&](bool always) {
        trimTrailingSpaces(current);
        if (always || !current.empty()) {
            out.lines.push_back(std::move(current));
            out.starts.push_back(currentStart);
        }
        current.clear();
        currentCells = 0;
    };
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '\n') {
            flush(true);
            atWrap = false;
            currentStart = i + 1;
            ++i;
            continue;
        }
        const FoldCluster cluster = foldClusterAt(text, i);
        if (cluster.cells <= 0) {
            // A mark with no base to anchor it to renders as nothing, so it
            // never wraps either.
            ++i;
            continue;
        }
        if (currentCells > 0 && currentCells + cluster.cells > maxCols) {
            flush(false);
            atWrap = true;
            currentStart = i;
        }
        if (atWrap && cluster.utf8 == " ") {
            i += cluster.utf8.size();
            continue;
        }
        atWrap = false;
        current += cluster.utf8;
        currentCells += cluster.cells;
        i += cluster.utf8.size();
    }
    flush(false);
    return out;
}

// The visible prefix of `text` cut at `maxCells` cells, grapheme-exact.
std::string cutAtCells(std::string_view text, int maxCells) {
    std::string out;
    int cells = 0;
    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '\n') break;  // the ellipsis replaces the whole tail
        const FoldCluster cluster = foldClusterAt(text, i);
        if (cluster.cells <= 0) {
            ++i;
            continue;
        }
        if (cells + cluster.cells > maxCells) break;
        cells += cluster.cells;
        out += cluster.utf8;
        i += cluster.utf8.size();
    }
    return out;
}

}  // namespace

std::vector<RailCommand> pairRailCommands(std::span<const CommandMark> marks) {
    std::vector<RailCommand> commands;
    pairRailCommandsInto(marks, commands);
    return commands;
}

void pairRailCommandsInto(std::span<const CommandMark> marks,
                          std::vector<RailCommand>& commands) {
    // Commands anchor on C (command start), not A: real shells commonly run
    // two emitters side by side (our snippet plus an omz/IDE termsupport),
    // so A and D arrive in duplicated, interleaved clusters around each real
    // command -- our A lands before the other hook's D for the *previous*
    // command. Pairing on A grew one phantom dash per duplicate and copied
    // foreign exit codes. So: a C opens the command, the nearest A before it
    // anchors it (still the spec's PromptStart anchor), the first D closes
    // it, and anything else -- orphan D, C with no prompt context, a prompt
    // that never reaches a C -- stays invisible.
    commands.clear();
    int anchorRow = -1;
    bool haveAnchor = false;
    bool open = false;
    RailCommand command;
    for (const CommandMark& mark : marks) {
        switch (mark.event) {
            case MarkEvent::PromptStart:
                anchorRow = mark.row;
                haveAnchor = true;
                break;
            case MarkEvent::CommandStart:
                if (open) break;  // duplicated C within one command cluster
                if (!haveAnchor) break;
                command = RailCommand{};
                command.row = anchorRow;
                open = true;
                break;
            case MarkEvent::CommandDone:
                if (!open) break;  // orphan D: belongs to no open command
                if (command.done) break;  // duplicated D: first one wins
                command.exitCode = mark.exitCode;
                command.done = true;
                commands.push_back(command);
                open = false;
                break;
            case MarkEvent::PromptEnd:
                break;  // the hover preview reads B itself; pairing skips it
        }
    }
    if (open) commands.push_back(command);  // still running: no D yet
}

bool railVisible(bool altScreen, int historyLines, int viewportRows,
                 int commandCount, int paneCols, bool railShow) {
    return !altScreen && historyLines > viewportRows && commandCount >= 2 &&
           paneCols >= kRailMinPaneCols && railShow;
}

float railDashWidth(float hoverT) {
    const float t = std::clamp(hoverT, 0.0f, 1.0f);
    return static_cast<float>(kRailMarkWidthPx) +
           static_cast<float>(kRailMarkHoverWidthPx - kRailMarkWidthPx) * t;
}

bool RailHoverAnimation::advance(uint64_t nowMs, int hovered) {
    if (!hasLast_) {
        lastMs_ = nowMs;
        hasLast_ = true;
    }
    const float dt = nowMs > lastMs_ ? static_cast<float>(nowMs - lastMs_)
                                     : 0.0f;
    lastMs_ = nowMs;

    bool targetChanged = false;
    if (hovered != hovered_) {
        hovered_ = hovered;
        targetChanged = true;
        for (auto& [index, entry] : entries_) {
            entry.target = index == hovered_;
        }
        if (hovered_ >= 0) {
            Entry& entry = entries_[hovered_];
            entry.target = true;
        }
    }
    if (dt <= 0.0f) return targetChanged;

    const float step = 1.0f - std::exp(-dt / kRailHoverTauMs);
    bool changed = targetChanged;
    for (auto it = entries_.begin(); it != entries_.end();) {
        Entry& entry = it->second;
        const float target = entry.target ? 1.0f : 0.0f;
        const float before = entry.value;
        if (entry.value != target) {
            entry.value += (target - entry.value) * step;
            if (std::abs(target - entry.value) <= kRailHoverSnap) {
                entry.value = target;
            }
            if (entry.value != before) changed = true;
        }
        if (!entry.target && entry.value == 0.0f) {
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
    return changed;
}

float RailHoverAnimation::value(int commandIndex) const {
    const auto it = entries_.find(commandIndex);
    return it == entries_.end() ? 0.0f : it->second.value;
}

bool RailHoverAnimation::animating() const {
    for (const auto& [index, entry] : entries_) {
        (void)index;
        if (entry.value != (entry.target ? 1.0f : 0.0f)) return true;
    }
    return false;
}

void RailHoverAnimation::reset() {
    entries_.clear();
    hovered_ = -1;
    lastMs_ = 0;
    hasLast_ = false;
}

int railActiveIndex(std::span<const RailCommand> commands, int currentRow) {
    int active = 0;
    for (std::size_t i = 0; i < commands.size(); ++i) {
        if (commands[i].row <= currentRow) active = static_cast<int>(i);
    }
    return active;
}

int railActiveAnchor(std::span<const RailCommand> commands, int currentRow) {
    if (commands.empty()) return 0;
    return commands[static_cast<size_t>(railActiveIndex(commands, currentRow))]
        .row;
}

MarkerRailOverlay layoutMarkerRail(Rect track, int currentRow,
                                   std::span<const RailCommand> commands,
                                   int scrollPx) {
    MarkerRailOverlay overlay;
    layoutMarkerRailInto(overlay, track, currentRow, commands, scrollPx);
    return overlay;
}

void layoutMarkerRailInto(MarkerRailOverlay& overlay, Rect track,
                          int currentRow,
                          std::span<const RailCommand> commands,
                          int scrollPx) {
    overlay.track = track;
    overlay.frame = Rect{};
    overlay.dashes.clear();
    overlay.contentHeight = 0;
    overlay.scrollPx = 0;
    overlay.maxScrollPx = 0;
    overlay.activeAnchorRow = 0;
    overlay.historyLines = 0;
    overlay.hoveredDash = -1;
    if (track.w <= 0 || track.h <= 0 || commands.size() < 2) return;

    const int count = static_cast<int>(commands.size());
    // Content geometry: one kRailPitchPx row per command plus the inset at
    // both ends; row i's centre sits at inset + i * pitch. Two commands
    // therefore occupy 22 px, centred on the track -- exactly the compact
    // two-tick stack the reference renders.
    const int contentHeight = 2 * kRailInsetPx + (count - 1) * kRailPitchPx;
    // The framed window: content height when it fits, otherwise the
    // reference cap (420 px, and never closer than 64 px to the track's
    // ends).
    const int frameCap =
        std::min(kRailMaxFrameHeightPx,
                 std::max(0, track.h - kRailFrameEndMarginPx));
    const int frameHeight = std::min(contentHeight, frameCap);
    // A multi-command frame that cannot show two rows is a one-dash list, not
    // a navigator. This is the short-pane case in a split layout; the full
    // content height for two commands is 2*inset + pitch. A one-command list
    // keeps its single row here: the visibility predicate hides it anyway.
    if (frameHeight <= 0) return;
    if (commands.size() >= 2 &&
        frameHeight < 2 * kRailInsetPx + kRailPitchPx) {
        return;
    }

    const int frameTop = track.y + (track.h - frameHeight) / 2;
    const int maxScroll = std::max(0, contentHeight - frameHeight);

    const int active = railActiveIndex(commands, currentRow);
    overlay.activeAnchorRow = commands[static_cast<size_t>(active)].row;
    overlay.frame = Rect{track.x, frameTop, track.w, frameHeight};
    overlay.contentHeight = contentHeight;
    overlay.maxScrollPx = maxScroll;

    // The active row centres itself while the ladder scrolls. A manual
    // scroll (the wheel over the rail) takes over until the active command
    // changes, which is when App drops the override.
    int autoScroll = 0;
    if (maxScroll > 0) {
        const int activeCentre = kRailInsetPx + active * kRailPitchPx;
        autoScroll = std::clamp(activeCentre - frameHeight / 2, 0, maxScroll);
    }
    const int scroll =
        scrollPx >= 0 ? std::clamp(scrollPx, 0, maxScroll) : autoScroll;
    overlay.scrollPx = scroll;

    overlay.dashes.reserve(
        static_cast<size_t>(frameHeight / kRailPitchPx) + 1);
    for (int i = 0; i < count; ++i) {
        // Row i's top in content space is inset - pitch/2 + i*pitch, leaving
        // the one-pixel pad above the first row and below the last one.
        const int rowY = frameTop + kRailInsetPx - kRailPitchPx / 2 +
                         i * kRailPitchPx - scroll;
        // The frame clips like the reference scroller: only rows wholly
        // inside the window draw (a partial row at either end would spill
        // past the centred frame).
        if (rowY < frameTop || rowY + kRailPitchPx > frameTop + frameHeight) {
            continue;
        }
        const RailCommand& command = commands[static_cast<size_t>(i)];
        RailDash dash;
        dash.rect = Rect{track.x, rowY, track.w, kRailPitchPx};
        dash.index = i;
        dash.anchorRow = command.row;
        dash.exitCode = command.exitCode;
        dash.done = command.done;
        dash.current = i == active;
        overlay.dashes.push_back(dash);
    }
    return;
}

Rect railHotZone(Rect track) {
    // The rail rides the scrollbar on the right edge: the slop reaches into
    // the last grid column, the window edge needs no margin.
    return Rect{track.x - kRailHotSlopPx, track.y,
                track.w + kRailHotSlopPx, track.h};
}

Rect railHotZone(const MarkerRailOverlay& rail) {
    if (!rail.visible()) return Rect{};
    // Only the centred ladder window is chrome: the track above and below it
    // still belongs to the terminal (and the scrollbar keeps its own lane).
    const Rect& frame = rail.frame;
    return Rect{frame.x - kRailHotSlopPx, frame.y,
                frame.w + kRailHotSlopPx, frame.h};
}

int railDashAt(const MarkerRailOverlay& rail, float x, float y) {
    if (!railHotZone(rail).contains(static_cast<int>(x),
                                    static_cast<int>(y))) {
        return -1;
    }
    for (std::size_t i = 0; i < rail.dashes.size(); ++i) {
        const Rect& rect = rail.dashes[i].rect;
        // Rows tile the frame at the fixed pitch, so any y inside a row hits
        // it; there is no dead slop between neighbouring marks.
        if (y >= static_cast<float>(rect.y) &&
            y < static_cast<float>(rect.y + rect.h)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int railJumpOffset(const MarkerRailOverlay& rail, int anchorRow) {
    const int depth = std::max(0, rail.historyLines);
    return std::clamp(depth - anchorRow, 0, depth);
}

std::string railStatusText(int exitCode, UiLanguage language) {
    // The success word rides the locale facility the menu labels use
    // (core/Locale.h); the failure spelling is locale-neutral.
    if (exitCode == 0) return tr(language, "✓ ok", "✓ 成功");
    return "✗ exit " + std::to_string(exitCode);
}

std::vector<std::string> foldCommandText(std::string_view text, int maxCols,
                                         int maxLines) {
    std::vector<std::string> lines;
    if (maxCols <= 0 || maxLines <= 0) return lines;

    const WrapResult wrapped = wrapLines(text, maxCols);
    lines = std::move(wrapped.lines);
    // Trailing empty lines are the echoed Enter, not content (the
    // extraction trims them; the fold stays robust to its own inputs too).
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    if (static_cast<int>(lines.size()) <= maxLines) return lines;

    // Overflow: the last visible line keeps the cells that still fit and
    // ends in a one-cell ellipsis. The visible prefix restarts where line
    // maxLines - 1 begins in the byte stream and spans to the end of that
    // logical line; the ellipsis stands for everything after it.
    std::string_view rest = text.substr(wrapped.starts[maxLines - 1]);
    if (const size_t nl = rest.find('\n'); nl != std::string_view::npos) {
        rest = rest.substr(0, nl);
    }
    std::string tail = cutAtCells(rest, maxCols - 1);
    trimTrailingSpaces(tail);
    tail += "…";
    lines.resize(static_cast<size_t>(maxLines) - 1);
    lines.push_back(std::move(tail));
    return lines;
}

std::string railTooltipCommandLine(std::string_view commandText) {
    const int cols =
        std::max(1, kRailTooltipMaxCols - kRailTooltipCommandPrefixCells);
    const std::vector<std::string> lines =
        foldCommandText(commandText, cols, kRailTooltipMaxCommandLines);
    if (lines.empty()) return {};
    return std::string(kRailTooltipCommandPrefix) + lines.front();
}

bool railTooltipLineIsOutput(const RailTooltip& tooltip, int index) {
    return index >= tooltip.outputBegin && index < tooltip.outputEnd;
}

std::string tailCommandLines(std::string_view text, int maxLines) {
    if (maxLines <= 0) return {};
    std::vector<std::string_view> lines;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string_view::npos) end = text.size();
        const std::string_view line = text.substr(start, end - start);
        if (line.find_first_not_of(' ') != std::string_view::npos) {
            lines.push_back(line);
            if (static_cast<int>(lines.size()) > maxLines) {
                lines.erase(lines.begin());
            }
        }
        if (end == text.size()) break;
        start = end + 1;
    }
    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) out.push_back('\n');
        out += lines[i];
    }
    return out;
}

Rect railTooltipRect(Rect anchor, int panelW, int panelH, int windowW,
                     int windowH) {
    if (windowW <= 0 || windowH <= 0 || panelW <= 0 || panelH <= 0) {
        return Rect{};
    }
    const int centreY = anchor.y + anchor.h / 2;

    // Left of the lane: the rail is the right-edge chrome, so the card opens
    // over the terminal and never covers the marks. A panel wider than the
    // space to the left pins to the origin (the painter clips the overflow,
    // like the context menu in tiny windows).
    int x = anchor.x - kRailTooltipGapPx - panelW;
    x = std::max(x, 0);

    // Centred on the anchor; near the bottom edge the panel flips above the
    // anchor, and a panel taller than the window bottom-aligns. The top
    // edge clamps last so nothing goes negative.
    int y = centreY - panelH / 2;
    if (y + panelH > windowH) {
        y = centreY - panelH - kRailTooltipGapPx;
    }
    if (y + panelH > windowH) y = windowH - panelH;
    y = std::max(y, 0);
    return Rect{x, y, panelW, panelH};
}

}  // namespace pt
