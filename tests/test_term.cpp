// Terminal-core tests: parse real byte streams through libvterm and check the
// scrollback viewport, soft-wrap info and text extraction the renderer and
// clipboard rely on.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#include "term/VTermEngine.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,   \
                         __LINE__, #cond);                                \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

#define CHECK_EQ_STR(actual, expected)                                    \
    do {                                                                  \
        const std::string a_ = (actual);                                  \
        const std::string e_ = (expected);                                \
        if (a_ != e_) {                                                   \
            std::fprintf(stderr, "%s:%d: expected \"%s\", got \"%s\"\n",   \
                         __FILE__, __LINE__, e_.c_str(), a_.c_str());     \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

struct Engine {
    VTermEngine engine;
    std::string output;

    bool init(int cols, int rows, size_t scrollback = 1u << 20) {
        std::string err;
        if (!engine.init(cols, rows,
                         [this](std::string_view bytes) {
                             output.append(bytes.data(), bytes.size());
                         },
                         &err)) {
            std::fprintf(stderr, "engine init failed: %s\n", err.c_str());
            return false;
        }
        engine.setScrollbackLimit(scrollback);
        return true;
    }

    void feed(std::string_view bytes) { engine.feed(bytes); }

    std::string row(int y) const {
        return engine.toUtf8(0, y, engine.cols() - 1, y);
    }
};

bool sameCell(const Cell& a, const Cell& b) {
    return a.cp == b.cp && a.fg == b.fg && a.bg == b.bg &&
           a.flags == b.flags;
}

// SDL3 key codes and modifier bits from SDL_keycode.h. The test does not
// include SDL headers: popterm_term keeps SDL as a private dependency, and
// these values are part of SDL's stable ABI.
constexpr uint32_t kSdlKeyLeft = 0x40000050u;
constexpr uint32_t kSdlKeyRight = 0x4000004fu;
constexpr uint32_t kSdlKeyUp = 0x40000052u;
constexpr uint32_t kSdlKeyBackspace = 0x08u;
constexpr uint32_t kSdlKeyDelete = 0x7fu;
constexpr uint32_t kSdlKeyKpEnter = 0x40000058u;
constexpr uint32_t kSdlKeyTab = 0x09u;
constexpr uint32_t kSdlKeyReturn = 0x0du;
constexpr uint32_t kSdlKeyEscape = 0x1bu;
constexpr uint16_t kSdlModShift = 0x0003u;
constexpr uint16_t kSdlModCtrl = 0x00c0u;
constexpr uint16_t kSdlModAlt = 0x0300u;
constexpr uint16_t kSdlModGui = 0x0c00u;

// ScreenView::row() is ephemeral, so snapshot it before touching cell().
void checkRowMatchesCells(const Engine& t, int y) {
    const std::span<const Cell> span = t.engine.row(y);
    CHECK(span.size() == static_cast<size_t>(t.engine.cols()));
    const std::vector<Cell> snapshot(span.begin(), span.end());
    for (int x = 0; x < t.engine.cols(); ++x) {
        CHECK(sameCell(snapshot[static_cast<size_t>(x)],
                       t.engine.cell(x, y)));
    }
}

// Compares cellCluster() with the codepoints libvterm stored for the cell.
void checkCluster(const Engine& t, int x, int y,
                  std::initializer_list<uint32_t> expected) {
    const std::span<const uint32_t> cluster = t.engine.cellCluster(x, y);
    if (cluster.size() != expected.size()) {
        std::fprintf(stderr,
                     "cellCluster(%d,%d): expected %zu codepoint(s), got %zu:",
                     x, y, expected.size(), cluster.size());
        for (uint32_t cp : cluster) std::fprintf(stderr, " U+%04X", cp);
        std::fprintf(stderr, " (wanted");
        for (uint32_t cp : expected) std::fprintf(stderr, " U+%04X", cp);
        std::fprintf(stderr, ")\n");
        ++gFailures;
        return;
    }
    size_t i = 0;
    for (uint32_t cp : expected) {
        CHECK(cluster[i] == cp);
        ++i;
    }
}

void testScrollbackViewport() {
    Engine t;
    CHECK(t.init(10, 3));
    t.feed("1\r\n2\r\n3\r\n4\r\n5");

    CHECK(t.engine.historyLines() == 2);
    CHECK_EQ_STR(t.row(0), "3");
    CHECK_EQ_STR(t.row(1), "4");
    CHECK_EQ_STR(t.row(2), "5");

    t.engine.scrollUp(1);
    CHECK(t.engine.scrollOffset() == 1);
    CHECK_EQ_STR(t.row(0), "2");
    CHECK_EQ_STR(t.row(1), "3");
    CHECK_EQ_STR(t.row(2), "4");
    CHECK(!t.engine.cursor().visible);

    // Clamped at the oldest line, not past it.
    t.engine.scrollUp(99);
    CHECK(t.engine.scrollOffset() == 2);
    CHECK_EQ_STR(t.row(0), "1");
    CHECK_EQ_STR(t.row(1), "2");

    t.engine.scrollDown(99);
    CHECK(t.engine.scrollOffset() == 0);
    CHECK_EQ_STR(t.row(0), "3");
    CHECK(t.engine.cursor().visible);
}

void testScrollbackByteLimit() {
    Engine t;
    // Every short line is about 120 bytes (per-line overhead, five-byte text
    // and one style run); two lines must not fit into 200 bytes.
    CHECK(t.init(20, 2, 200));
    for (int i = 0; i < 10; ++i) {
        t.feed("line");
        t.feed(std::to_string(i));
        t.feed("\r\n");
    }
    CHECK(t.engine.historyLines() == 1);

    t.engine.setScrollbackLimit(0);
    CHECK(t.engine.historyLines() == 0);
    t.engine.scrollUp(3);
    CHECK(t.engine.scrollOffset() == 0);
}

void testScrollSticksToText() {
    Engine t;
    CHECK(t.init(6, 2));
    t.feed("a\r\nb\r\nc");
    CHECK(t.engine.historyLines() == 1);

    t.engine.scrollUp(1);
    CHECK_EQ_STR(t.row(0), "a");
    CHECK_EQ_STR(t.row(1), "b");

    // New output must not yank the viewport while the user is reading history.
    t.feed("\r\nd");
    CHECK(t.engine.historyLines() == 2);
    CHECK(t.engine.scrollOffset() == 2);
    CHECK_EQ_STR(t.row(0), "a");
    CHECK_EQ_STR(t.row(1), "b");
}

void testSoftWrap() {
    Engine t;
    CHECK(t.init(4, 3));
    t.feed("abcde");

    CHECK_EQ_STR(t.row(0), "abcd");
    CHECK_EQ_STR(t.row(1), "e");
    CHECK(!t.engine.rowWrapped(0));
    CHECK(t.engine.rowWrapped(1));
    // A wrapped pair is one logical line: no newline inserted.
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 3, 1), "abcde");
}

void testTrailingBlanksAndNewlines() {
    Engine t;
    CHECK(t.init(8, 3));
    t.feed("aa\r\nbb");
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 7, 1), "aa\nbb");
}

void testSelectionAcrossHistory() {
    Engine t;
    CHECK(t.init(6, 2));
    t.feed("one\r\ntwo\r\nthree");

    CHECK(t.engine.historyLines() == 1);
    t.engine.scrollUp(1);
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 5, 1), "one\ntwo");
}

// Absolute-row text extraction: the selection can address history and the
// live grid at once, independent of the viewport, and keeps toUtf8()'s
// soft-wrap/hard-break/trailing-blank rules.
void testAbsoluteSelectionText() {
    Engine t;
    CHECK(t.init(6, 2));
    t.feed("one\r\ntwo\r\nthree");
    CHECK(t.engine.historyLines() == 1);

    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 0, 5, 2), "one\ntwo\nthree");
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 0, 5, 1), "one\ntwo");
    CHECK_EQ_STR(t.engine.toUtf8Absolute(1, 0, 1, 1), "ne\ntw");
    // A range that runs past either end clamps to the surviving rows; the
    // absolute coordinates do not depend on how far the viewport is scrolled.
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, -5, 5, 99),
                 "one\ntwo\nthree");
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 99, 5, 100), "");

    t.engine.scrollUp(1);
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 5, 1), "one\ntwo");
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 0, 5, 2), "one\ntwo\nthree");
    t.engine.scrollToBottom();
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 1, 5, 2), "two\nthree");

    // Hard breaks bound every logical line; nothing wraps here.
    CHECK(t.engine.logicalLineBounds(0).first == 0);
    CHECK(t.engine.logicalLineBounds(0).second == 0);
    CHECK(t.engine.logicalLineBounds(1).first == 1);
    CHECK(t.engine.logicalLineBounds(1).second == 1);
    CHECK(t.engine.logicalLineBounds(2).first == 2);
    CHECK(t.engine.logicalLineBounds(2).second == 2);
}

// A soft wrap is one logical line for both the absolute copy and the triple
// click bounds, including when the seam sits between history and the live
// grid.
void testAbsoluteSelectionSoftWrap() {
    Engine t;
    CHECK(t.init(4, 2));
    t.feed("abcdefg");
    CHECK(t.engine.rowWrapped(1));
    CHECK(t.engine.rowWrappedAbsolute(1));
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 0, 3, 1), "abcdefg");
    auto bounds = t.engine.logicalLineBounds(0);
    CHECK(bounds.first == 0 && bounds.second == 1);
    bounds = t.engine.logicalLineBounds(1);
    CHECK(bounds.first == 0 && bounds.second == 1);

    // Scrolling pushes the first row into history while the continuation flag
    // stays on the live row, so the logical line crosses the buffer boundary.
    t.feed("\r\nx");
    CHECK(t.engine.historyLines() == 1);
    CHECK(t.engine.rowWrappedAbsolute(1));
    bounds = t.engine.logicalLineBounds(0);
    CHECK(bounds.first == 0 && bounds.second == 1);
    bounds = t.engine.logicalLineBounds(2);
    CHECK(bounds.first == 2 && bounds.second == 2);
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 0, 3, 2), "abcdefg\nx");

    // Both halves of the wrapped line can end up in history.
    t.feed("\r\n\r\n\r\n");
    CHECK(t.engine.historyLines() >= 2);
    CHECK(t.engine.rowWrappedAbsolute(1));
    bounds = t.engine.logicalLineBounds(1);
    CHECK(bounds.first == 0 && bounds.second == 1);
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 0, 3, 1), "abcdefg");

    // The alternate screen is a different buffer: its first wrapped row must
    // not glue onto the primary history's last line.
    Engine alt;
    CHECK(alt.init(4, 2));
    alt.feed("a\r\nb\r\nc");
    CHECK(alt.engine.historyLines() >= 1);
    alt.feed("\x1b[?1049h");
    alt.feed("abcdefg");
    const int firstLive = alt.engine.historyLines();
    CHECK(alt.engine.rowWrappedAbsolute(firstLive + 1));
    const auto altBounds = alt.engine.logicalLineBounds(firstLive + 1);
    CHECK(altBounds.first == firstLive);
    CHECK(altBounds.second == firstLive + 1);
}

// A stored history line drops its trailing blanks. The absolute copy pads
// them back exactly like toUtf8() does, so a soft-wrap seam stays intact.
void testAbsoluteSelectionWrapBlanks() {
    Engine t;
    CHECK(t.init(4, 2));
    t.feed("ab  cd");
    CHECK(t.engine.rowWrapped(1));
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 0, 3, 1), "ab  cd");

    t.feed("\r\nx");
    CHECK(t.engine.historyLines() == 1);
    CHECK(t.engine.rowWrappedAbsolute(1));
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 0, 3, 2), "ab  cd\nx");
}

void testAbsoluteSelectionWideAndHistory() {
    Engine t;
    CHECK(t.init(10, 3));
    t.feed("你好\r\n");
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 0, 3, 0), "你好");

    t.feed("\r\n\r\n\r\n");
    CHECK(t.engine.historyLines() >= 1);
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 0, 3, 0), "你好");
    t.engine.scrollUp(99);
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 0, 3, 0), "你好");
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 3, 0), "你好");
}

// evictedLines() is the monotonic signal App uses instead of historyLines(),
// which stops changing once the scrollback byte budget is full.
void testSelectionEvictionCounter() {
    Engine t;
    CHECK(t.init(4, 2));
    CHECK(t.engine.evictedLines() == 0);
    t.engine.setScrollbackLimit(0);
    t.feed("a\r\nb\r\nc");
    const uint64_t first = t.engine.evictedLines();
    CHECK(first >= 1);
    t.feed("\r\nd");
    CHECK(t.engine.evictedLines() > first);

    // A budget too small for a single line still has to count the row: the
    // live grid scrolled, so absolute anchors moved even though history stayed
    // empty.
    Engine tiny;
    CHECK(tiny.init(4, 2));
    tiny.engine.setScrollbackLimit(4);
    tiny.feed("a\r\nb\r\nc");
    CHECK(tiny.engine.historyLines() == 0);
    CHECK(tiny.engine.evictedLines() >= 1);

    Engine capped;
    CHECK(capped.init(4, 2, 1024));
    for (int i = 0; i < 40; ++i) capped.feed("a\r\n");
    const int kept = capped.engine.historyLines();
    const uint64_t evicted = capped.engine.evictedLines();
    CHECK(kept >= 1);
    CHECK(evicted >= 1);
    // At the byte cap the history size stays put while evictions continue.
    for (int i = 0; i < 10; ++i) capped.feed("b\r\n");
    CHECK(capped.engine.historyLines() == kept);
    CHECK(capped.engine.evictedLines() > evicted);
}

void testWideCharacters() {
    Engine t;
    CHECK(t.init(10, 3));
    t.feed("你好\r\n");

    CHECK(t.engine.cell(0, 0).cp == 0x4F60);
    CHECK(t.engine.cell(0, 0).width() == 2);
    CHECK(t.engine.cell(1, 0).isWideRight());
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 3, 0), "你好");

    // The right half must survive a trip through scrollback.
    t.feed("\r\n\r\n\r\n");
    CHECK(t.engine.historyLines() >= 1);
    t.engine.scrollUp(99);
    CHECK(t.engine.cell(0, 0).cp == 0x4F60);
    CHECK(t.engine.cell(0, 0).width() == 2);
    CHECK(t.engine.cell(1, 0).isWideRight());
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 3, 0), "你好");
}

void testUtf8RoundTrip() {
    Engine t;
    CHECK(t.init(12, 2));
    t.feed("héllo 世界");
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 11, 0), "héllo 世界");
}

void testAltScreenHasNoScrollback() {
    Engine t;
    CHECK(t.init(8, 3));
    t.feed("before\r\n\r\n\r\n\r\n");
    CHECK(t.engine.historyLines() >= 1);

    t.feed("\x1b[?1049h");
    CHECK(t.engine.modes().altScreen);
    CHECK_EQ_STR(t.row(0), "");
    t.engine.scrollUp(5);
    CHECK(t.engine.scrollOffset() == 0);

    t.feed("\x1b[?1049l");
    CHECK(!t.engine.modes().altScreen);
    CHECK(t.engine.historyLines() >= 1);
}

void testResizeKeepsHistorySane() {
    Engine t;
    CHECK(t.init(10, 3));
    for (int i = 0; i < 50; ++i) t.feed("x\r\n");
    const int before = t.engine.historyLines();
    CHECK(before >= 40);

    // Reflow moves rows between the grid and the scrollback; neither the line
    // count nor the viewport may run away.
    t.engine.resize(10, 5);
    CHECK(t.engine.rows() == 5);
    CHECK(t.engine.historyLines() > 0);
    CHECK(t.engine.historyLines() <= before + 5);

    t.engine.resize(10, 2);
    CHECK(t.engine.rows() == 2);
    t.engine.scrollToBottom();
    CHECK(t.engine.scrollOffset() == 0);
    CHECK(t.engine.anyDirty());  // resize forces a repaint
}

void testTitleAndBell() {
    Engine t;
    CHECK(t.init(10, 3));
    CHECK_EQ_STR(t.engine.title(), "");

    t.feed("\x1b]0;popterm test\x07");
    CHECK_EQ_STR(t.engine.title(), "popterm test");

    CHECK(t.engine.takeBellCount() == 0);
    t.feed("\a");
    CHECK(t.engine.takeBellCount() == 1);
    CHECK(t.engine.takeBellCount() == 0);
}

void testPasteUsesPtyOutput() {
    Engine t;
    CHECK(t.init(10, 3));
    t.engine.sendPaste("hello");
    CHECK_EQ_STR(t.output, "hello");

    // Bracketed-paste markers only appear when the application enabled 2004.
    t.output.clear();
    t.feed("\x1b[?2004h");
    t.engine.sendPaste("hi");
    CHECK_EQ_STR(t.output, "\x1b[200~hi\x1b[201~");
}

void testOptionKeyModeNative() {
    Engine t;
    CHECK(t.init(10, 3));

    // The default policy reproduces the long-standing encoding.
    t.engine.keyEvent(kSdlKeyLeft, kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b[1;3D");
    t.output.clear();
    t.engine.keyEvent(kSdlKeyRight, kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b[1;3C");
    t.output.clear();
    t.engine.keyEvent('b', kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b" "b");
    t.output.clear();
    t.engine.keyEvent(kSdlKeyBackspace, kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b\x7f");
}

void testOptionKeyModeMacCompose() {
    Engine t;
    // The policy is injected before init() by the platform layer.
    t.engine.setOptionKeyMode(VTermEngine::OptionKeyMode::MacCompose);
    CHECK(t.init(10, 3));

    // Pure Option+Left/Right is word motion, not a modified cursor key.
    t.engine.keyEvent(kSdlKeyLeft, kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b" "b");
    t.output.clear();
    t.engine.keyEvent(kSdlKeyRight, kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b" "f");
    t.output.clear();

    // Printable keys are left to TEXT_INPUT so the layout can compose them;
    // Shift does not change that.
    t.engine.keyEvent('b', kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "");
    t.engine.keyEvent('B', kSdlModAlt | kSdlModShift, true);
    CHECK_EQ_STR(t.output, "");

    // Special keys keep the Native encoding.
    t.engine.keyEvent(kSdlKeyBackspace, kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b\x7f");
    t.output.clear();
    t.engine.keyEvent(kSdlKeyDelete, kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b[3;3~");
    t.output.clear();

    // Ctrl combinations (and GUI chords) are not composition.
    t.engine.keyEvent('b', kSdlModCtrl | kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b\x02");
    t.output.clear();
    t.engine.keyEvent(kSdlKeyLeft, kSdlModGui | kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b[1;3D");
    t.output.clear();

    // Only the unshifted Option+arrow form is rewritten.
    t.engine.keyEvent(kSdlKeyUp, kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b[1;3A");
    t.output.clear();
    t.engine.keyEvent(kSdlKeyLeft, kSdlModAlt | kSdlModShift, true);
    CHECK_EQ_STR(t.output, "\x1b[1;4D");
}

void testOptionKeyModeMacMeta() {
    Engine t;
    CHECK(t.init(10, 3));
    // A config reload may switch the policy on a live session.
    t.engine.setOptionKeyMode(VTermEngine::OptionKeyMode::MacMeta);

    t.engine.keyEvent(kSdlKeyLeft, kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b" "b");
    t.output.clear();
    t.engine.keyEvent(kSdlKeyRight, kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b" "f");
    t.output.clear();
    // Meta keeps the ESC-prefixed letter encoding.
    t.engine.keyEvent('b', kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b" "b");
    t.output.clear();
    t.engine.keyEvent(kSdlKeyBackspace, kSdlModAlt, true);
    CHECK_EQ_STR(t.output, "\x1b\x7f");
}

void testOptionKeyModeModifiedArrows() {
    const VTermEngine::OptionKeyMode modes[] = {
        VTermEngine::OptionKeyMode::Native,
        VTermEngine::OptionKeyMode::MacCompose,
        VTermEngine::OptionKeyMode::MacMeta,
    };
    for (const VTermEngine::OptionKeyMode mode : modes) {
        Engine t;
        t.engine.setOptionKeyMode(mode);
        CHECK(t.init(10, 3));

        t.engine.keyEvent(kSdlKeyLeft, kSdlModShift, true);
        CHECK_EQ_STR(t.output, "\x1b[1;2D");
        t.output.clear();
        t.engine.keyEvent(kSdlKeyLeft, kSdlModCtrl, true);
        CHECK_EQ_STR(t.output, "\x1b[1;5D");
        t.output.clear();

        // DECCKM: unmodified arrows switch to SS3, while the macOS policies
        // still take pure Option+Left to the word-motion path.
        t.feed("\x1b[?1h");
        t.output.clear();
        t.engine.keyEvent(kSdlKeyLeft, 0, true);
        CHECK_EQ_STR(t.output, "\x1bOD");
        t.output.clear();
        t.engine.keyEvent(kSdlKeyLeft, kSdlModAlt, true);
        if (mode == VTermEngine::OptionKeyMode::Native) {
            CHECK_EQ_STR(t.output, "\x1b[1;3D");
        } else {
            CHECK_EQ_STR(t.output, "\x1b" "b");
        }
    }
}

std::string hexBytes(std::string_view bytes) {
    std::string out;
    char buf[4];
    for (const unsigned char ch : bytes) {
        std::snprintf(buf, sizeof(buf), "%02x ", ch);
        out += buf;
    }
    if (!out.empty()) out.pop_back();
    return out;
}

// Sends one key press and compares the exact bytes written to the PTY. The
// hex dump keeps the NUL/ESC bytes in the control-byte table readable.
void checkKeyOutput(Engine& t, uint32_t key, uint16_t mod,
                    std::string_view expected) {
    t.output.clear();
    t.engine.keyEvent(key, mod, true);
    if (t.output == expected) return;
    std::fprintf(stderr, "key 0x%x mod 0x%x: expected [%s], got [%s]\n", key,
                 mod, hexBytes(expected).c_str(), hexBytes(t.output).c_str());
    ++gFailures;
}

void testCtrlLegacyControlBytes() {
    Engine t;
    CHECK(t.init(10, 3));

    // Ctrl+letters that have a traditional control byte; Shift does not
    // change the match.
    checkKeyOutput(t, 'i', kSdlModCtrl, "\x09");
    checkKeyOutput(t, 'i', kSdlModCtrl | kSdlModShift, "\x09");
    checkKeyOutput(t, 'j', kSdlModCtrl, "\x0a");
    checkKeyOutput(t, 'm', kSdlModCtrl, "\x0d");
    checkKeyOutput(t, 'm', kSdlModCtrl | kSdlModShift, "\x0d");

    // Ctrl+digits/punctuation is matched by the unshifted keycode.
    checkKeyOutput(t, '2', kSdlModCtrl, std::string_view("\x00", 1));
    checkKeyOutput(t, '2', kSdlModCtrl | kSdlModShift,
                   std::string_view("\x00", 1));
    checkKeyOutput(t, '4', kSdlModCtrl, "\x1c");
    checkKeyOutput(t, '6', kSdlModCtrl, "\x1e");
    checkKeyOutput(t, '[', kSdlModCtrl, "\x1b");
    checkKeyOutput(t, ']', kSdlModCtrl, "\x1d");
    checkKeyOutput(t, '\\', kSdlModCtrl, "\x1c");
    checkKeyOutput(t, '\\', kSdlModCtrl | kSdlModShift, "\x1c");
    checkKeyOutput(t, '/', kSdlModCtrl, "\x1f");
    checkKeyOutput(t, '/', kSdlModCtrl | kSdlModShift, "\x7f");
    checkKeyOutput(t, '-', kSdlModCtrl | kSdlModShift, "\x1f");

    // Ctrl+Backspace/Enter/Space.
    checkKeyOutput(t, kSdlKeyBackspace, kSdlModCtrl, "\x08");
    checkKeyOutput(t, kSdlKeyBackspace, kSdlModCtrl | kSdlModShift, "\x08");
    checkKeyOutput(t, '\r', kSdlModCtrl, "\x0d");
    checkKeyOutput(t, '\r', kSdlModCtrl | kSdlModShift, "\x0d");
    checkKeyOutput(t, kSdlKeyKpEnter, kSdlModCtrl, "\x0d");
    checkKeyOutput(t, ' ', kSdlModCtrl, std::string_view("\x00", 1));

    // Ctrl+Minus without Shift has no traditional byte and keeps libvterm's
    // encoding.
    checkKeyOutput(t, '-', kSdlModCtrl, "\x1b[45;5u");

    // Alt/GUI combinations are not rewritten; the existing encodings apply.
    checkKeyOutput(t, 'i', kSdlModCtrl | kSdlModAlt, "\x1b[105;7u");
    checkKeyOutput(t, kSdlKeyBackspace, kSdlModCtrl | kSdlModAlt,
                   "\x1b[127;7u");
    checkKeyOutput(t, '\r', kSdlModCtrl | kSdlModAlt, "\x1b[13;7u");
    checkKeyOutput(t, '/', kSdlModCtrl | kSdlModAlt, "\x1b[47;7u");
    checkKeyOutput(t, 'i', kSdlModCtrl | kSdlModGui, "\x1b[105;5u");

    // Pre-existing correct paths stay byte-identical.
    checkKeyOutput(t, ' ', kSdlModCtrl, std::string_view("\x00", 1));
    checkKeyOutput(t, '\\', kSdlModCtrl, "\x1c");
    checkKeyOutput(t, ']', kSdlModCtrl, "\x1d");
    checkKeyOutput(t, kSdlKeyBackspace, kSdlModAlt, "\x1b\x7f");
}

void testCtrlLegacyControlBytesAllModes() {
    const VTermEngine::OptionKeyMode modes[] = {
        VTermEngine::OptionKeyMode::Native,
        VTermEngine::OptionKeyMode::MacCompose,
        VTermEngine::OptionKeyMode::MacMeta,
    };
    for (const VTermEngine::OptionKeyMode mode : modes) {
        Engine t;
        t.engine.setOptionKeyMode(mode);
        CHECK(t.init(10, 3));

        checkKeyOutput(t, 'i', kSdlModCtrl, "\x09");
        checkKeyOutput(t, '/', kSdlModCtrl, "\x1f");
        checkKeyOutput(t, '/', kSdlModCtrl | kSdlModShift, "\x7f");
        checkKeyOutput(t, '-', kSdlModCtrl | kSdlModShift, "\x1f");
        checkKeyOutput(t, '6', kSdlModCtrl | kSdlModShift, "\x1e");
        checkKeyOutput(t, '[', kSdlModCtrl, "\x1b");
        checkKeyOutput(t, kSdlKeyBackspace, kSdlModCtrl, "\x08");
        checkKeyOutput(t, '\r', kSdlModCtrl | kSdlModShift, "\x0d");
        checkKeyOutput(t, kSdlKeyKpEnter, kSdlModCtrl, "\x0d");
        checkKeyOutput(t, ' ', kSdlModCtrl, std::string_view("\x00", 1));
    }
}

void testCmdEditKeysMac() {
    const VTermEngine::OptionKeyMode modes[] = {
        VTermEngine::OptionKeyMode::MacCompose,
        VTermEngine::OptionKeyMode::MacMeta,
    };
    for (const VTermEngine::OptionKeyMode mode : modes) {
        Engine t;
        t.engine.setOptionKeyMode(mode);
        CHECK(t.init(10, 3));

        checkKeyOutput(t, kSdlKeyLeft, kSdlModGui, "\x01");
        checkKeyOutput(t, kSdlKeyRight, kSdlModGui, "\x05");
        checkKeyOutput(t, kSdlKeyBackspace, kSdlModGui, "\x15");
        checkKeyOutput(t, kSdlKeyDelete, kSdlModGui, "\x0b");
        // Shift does not change the Cmd edit keys.
        checkKeyOutput(t, kSdlKeyLeft, kSdlModGui | kSdlModShift, "\x01");
        checkKeyOutput(t, kSdlKeyBackspace, kSdlModGui | kSdlModShift,
                       "\x15");

        // Cmd+Option+arrow keeps the existing word motion; Cmd+Ctrl keeps the
        // modified-cursor encoding. Neither turns into a Cmd edit byte.
        checkKeyOutput(t, kSdlKeyLeft, kSdlModGui | kSdlModAlt, "\x1b[1;3D");
        checkKeyOutput(t, kSdlKeyLeft, kSdlModGui | kSdlModCtrl,
                       "\x1b[1;5D");
        checkKeyOutput(t, kSdlKeyBackspace, kSdlModGui | kSdlModAlt,
                       "\x1b\x7f");
        checkKeyOutput(t, kSdlKeyBackspace, kSdlModGui | kSdlModCtrl,
                       "\x1b[127;5u");
    }
}

void testCmdEditKeysNative() {
    Engine t;
    CHECK(t.init(10, 3));

    // Native (Linux) has no Cmd semantics: GUI is ignored and the plain key
    // encoding is used.
    checkKeyOutput(t, kSdlKeyLeft, kSdlModGui, "\x1b[D");
    checkKeyOutput(t, kSdlKeyRight, kSdlModGui, "\x1b[C");
    checkKeyOutput(t, kSdlKeyBackspace, kSdlModGui, "\x7f");
    checkKeyOutput(t, kSdlKeyDelete, kSdlModGui, "\x1b[3~");
    checkKeyOutput(t, kSdlKeyLeft, kSdlModGui | kSdlModShift, "\x1b[1;2D");
}

// -- keyboard protocols: kitty flag 1 and modifyOtherKeys level 2 -------------

// Feeds one control sequence and returns the bytes the engine replied with.
std::string feedReply(Engine& t, std::string_view bytes) {
    t.output.clear();
    t.feed(bytes);
    return t.output;
}

void enableKittyKeyboard(Engine& t) { t.feed("\x1b[>1u"); }

void testKittyKeyboardStack() {
    Engine t;
    CHECK(t.init(10, 3));

    // No push yet: the query reports zero and adds no other output.
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");
    CHECK_EQ_STR(feedReply(t, "\x1b[>1u"), "");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?1u");

    // Bits 2/4/8/16 are masked away, both in the stack and in the reply.
    CHECK_EQ_STR(feedReply(t, "\x1b[>30u"), "");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");
    CHECK_EQ_STR(feedReply(t, "\x1b[<u"), "");  // drops the masked entry
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?1u");

    // Pop defaults to one entry and over-popping empties the stack.
    CHECK_EQ_STR(feedReply(t, "\x1b[>0u"), "");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");
    CHECK_EQ_STR(feedReply(t, "\x1b[<1u"), "");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?1u");
    CHECK_EQ_STR(feedReply(t, "\x1b[<9u"), "");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");
    CHECK_EQ_STR(feedReply(t, "\x1b[<u"), "");  // popping an empty stack
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");

    // A set on an empty stack starts a level of its own.
    CHECK_EQ_STR(feedReply(t, "\x1b[=1;1u"), "");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?1u");

    // Modes: 1 replaces, 2 ORs, 3 clears the requested bits.
    CHECK_EQ_STR(feedReply(t, "\x1b[=0;1u"), "");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");
    CHECK_EQ_STR(feedReply(t, "\x1b[=1;2u"), "");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?1u");
    CHECK_EQ_STR(feedReply(t, "\x1b[=2;2u"), "");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?1u");
    CHECK_EQ_STR(feedReply(t, "\x1b[=2;3u"), "");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?1u");
    CHECK_EQ_STR(feedReply(t, "\x1b[=1;3u"), "");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");

    // An unknown mode leaves the entry unchanged; it must not alias mode 3.
    CHECK_EQ_STR(feedReply(t, "\x1b[=1;1u"), "");
    CHECK_EQ_STR(feedReply(t, "\x1b[=1;4u"), "");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?1u");
}

void testKittyKeyboardStackDepth() {
    Engine t;
    CHECK(t.init(10, 3));

    // One zero entry followed by fifteen ones fills the stack exactly.
    t.feed("\x1b[>0u");
    for (int i = 0; i < 15; ++i) t.feed("\x1b[>1u");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?1u");

    // The next push evicts the oldest entry (the zero), so the top is zero.
    t.feed("\x1b[>0u");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");

    // Fifteen pops land on the oldest surviving entry, one more empties.
    t.feed("\x1b[<15u");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?1u");
    t.feed("\x1b[<1u");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");
}

void testKittyKeyboardEncoding() {
    Engine t;
    CHECK(t.init(20, 3));
    enableKittyKeyboard(t);
    t.output.clear();

    // Esc becomes CSI 27 u, with the modifier when one is held.
    checkKeyOutput(t, kSdlKeyEscape, 0, "\x1b[27u");
    checkKeyOutput(t, kSdlKeyEscape, kSdlModShift, "\x1b[27;2u");
    checkKeyOutput(t, kSdlKeyEscape, kSdlModAlt, "\x1b[27;3u");
    checkKeyOutput(t, kSdlKeyEscape, kSdlModCtrl, "\x1b[27;5u");

    // Ctrl/Alt printable keys report the unshifted codepoint.
    checkKeyOutput(t, 'c', kSdlModCtrl, "\x1b[99;5u");
    checkKeyOutput(t, 'c', kSdlModCtrl | kSdlModShift, "\x1b[99;6u");
    checkKeyOutput(t, 'c', kSdlModCtrl | kSdlModAlt, "\x1b[99;7u");
    // SDL's GUI bit is kitty's Super, which only counts alongside Ctrl/Alt.
    checkKeyOutput(t, 'c', kSdlModCtrl | kSdlModGui, "\x1b[99;13u");
    checkKeyOutput(t, 'c', kSdlModGui, "");
    checkKeyOutput(t, 'B', kSdlModCtrl | kSdlModShift, "\x1b[98;6u");
    checkKeyOutput(t, 'b', kSdlModAlt, "\x1b[98;3u");
    checkKeyOutput(t, 'b', kSdlModAlt | kSdlModShift, "\x1b[98;4u");
    checkKeyOutput(t, 'i', kSdlModCtrl, "\x1b[105;5u");
    checkKeyOutput(t, '[', kSdlModCtrl, "\x1b[91;5u");
    checkKeyOutput(t, ' ', kSdlModCtrl, "\x1b[32;5u");

    // Enter/Tab/Backspace are kitty's legacy exceptions.
    checkKeyOutput(t, kSdlKeyReturn, 0, "\r");
    checkKeyOutput(t, kSdlKeyReturn, kSdlModShift, "\r");
    checkKeyOutput(t, kSdlKeyReturn, kSdlModCtrl, "\r");
    checkKeyOutput(t, kSdlKeyTab, 0, "\t");
    checkKeyOutput(t, kSdlKeyTab, kSdlModShift, "\x1b[Z");
    checkKeyOutput(t, kSdlKeyTab, kSdlModCtrl, "\t");
    checkKeyOutput(t, kSdlKeyTab, kSdlModCtrl | kSdlModShift, "\x1b[9;6u");
    checkKeyOutput(t, kSdlKeyTab, kSdlModCtrl | kSdlModShift | kSdlModAlt,
                   "\x1b[9;8u");
    checkKeyOutput(t, kSdlKeyBackspace, 0, "\x7f");
    checkKeyOutput(t, kSdlKeyBackspace, kSdlModShift, "\x7f");
    checkKeyOutput(t, kSdlKeyBackspace, kSdlModCtrl, "\x08");
    checkKeyOutput(t, kSdlKeyBackspace, kSdlModAlt, "\x1b\x7f");

    // Arrows keep libvterm's cursor forms, unmodified or modified.
    checkKeyOutput(t, kSdlKeyLeft, 0, "\x1b[D");
    checkKeyOutput(t, kSdlKeyLeft, kSdlModShift, "\x1b[1;2D");
    checkKeyOutput(t, kSdlKeyLeft, kSdlModCtrl, "\x1b[1;5D");

    // Plain and Shift-only text keys stay on the TEXT_INPUT path.
    checkKeyOutput(t, 'b', 0, "");
    checkKeyOutput(t, 'B', kSdlModShift, "");
    t.output.clear();
    t.engine.textInput("b");
    CHECK_EQ_STR(t.output, "b");
}

void testKittyKeyboardOptionModes() {
    Engine compose;
    compose.engine.setOptionKeyMode(VTermEngine::OptionKeyMode::MacCompose);
    CHECK(compose.init(20, 3));
    enableKittyKeyboard(compose);
    // The macOS policy runs first: word motion and Cmd edit keys win, and
    // Option+printable still belongs to TEXT_INPUT.
    checkKeyOutput(compose, kSdlKeyLeft, kSdlModAlt, "\x1b" "b");
    checkKeyOutput(compose, 'b', kSdlModAlt, "");
    checkKeyOutput(compose, 'b', kSdlModAlt | kSdlModShift, "");
    checkKeyOutput(compose, 'b', kSdlModCtrl | kSdlModAlt, "\x1b[98;7u");
    checkKeyOutput(compose, kSdlKeyLeft, kSdlModGui, "\x01");
    checkKeyOutput(compose, kSdlKeyLeft, kSdlModGui | kSdlModCtrl,
                   "\x1b[1;5D");

    Engine native;
    CHECK(native.init(20, 3));
    enableKittyKeyboard(native);
    checkKeyOutput(native, 'b', kSdlModAlt, "\x1b[98;3u");
    checkKeyOutput(native, kSdlKeyLeft, kSdlModAlt, "\x1b[1;3D");

    Engine meta;
    meta.engine.setOptionKeyMode(VTermEngine::OptionKeyMode::MacMeta);
    CHECK(meta.init(20, 3));
    enableKittyKeyboard(meta);
    checkKeyOutput(meta, kSdlKeyLeft, kSdlModAlt, "\x1b" "b");
    checkKeyOutput(meta, 'b', kSdlModAlt, "\x1b[98;3u");
}

void testModifyOtherKeysLevel2() {
    Engine t;
    CHECK(t.init(20, 3));
    t.feed("\x1b[>4;2m");
    t.output.clear();

    checkKeyOutput(t, kSdlKeyReturn, kSdlModShift, "\x1b[27;2;13~");
    checkKeyOutput(t, kSdlKeyReturn, kSdlModCtrl, "\x1b[27;5;13~");
    checkKeyOutput(t, 'c', kSdlModCtrl | kSdlModShift, "\x1b[27;6;99~");
    checkKeyOutput(t, 'i', kSdlModCtrl, "\x1b[27;5;105~");
    checkKeyOutput(t, '[', kSdlModCtrl, "\x1b[27;5;91~");
    checkKeyOutput(t, kSdlKeyTab, kSdlModCtrl | kSdlModShift,
                   "\x1b[27;6;9~");
    checkKeyOutput(t, kSdlKeyTab, kSdlModShift, "\x1b[27;2;9~");
    checkKeyOutput(t, kSdlKeyTab, kSdlModCtrl, "\x1b[27;5;9~");
    checkKeyOutput(t, kSdlKeyBackspace, kSdlModCtrl, "\x1b[27;5;127~");

    // Unmodified keys and plain text keep their old encoding.
    checkKeyOutput(t, kSdlKeyReturn, 0, "\r");
    checkKeyOutput(t, kSdlKeyTab, 0, "\t");
    checkKeyOutput(t, kSdlKeyBackspace, 0, "\x7f");
    checkKeyOutput(t, 'b', 0, "");
    checkKeyOutput(t, 'B', kSdlModShift, "");

    // Levels 0 and 1 leave the traditional layer in charge.
    t.feed("\x1b[>4;1m");
    checkKeyOutput(t, 'c', kSdlModCtrl, "\x03");
    checkKeyOutput(t, kSdlKeyTab, kSdlModShift, "\x1b[Z");
    t.feed("\x1b[>4;0m");
    checkKeyOutput(t, 'c', kSdlModCtrl, "\x03");
    checkKeyOutput(t, 'i', kSdlModCtrl, "\x09");
    // Level 3 is unsupported too; only level 2 changes the encoding.
    t.feed("\x1b[>4;3m");
    checkKeyOutput(t, 'c', kSdlModCtrl, "\x03");
}

void testKeyboardProtocolPriority() {
    Engine t;
    CHECK(t.init(20, 3));
    enableKittyKeyboard(t);
    t.feed("\x1b[>4;2m");
    t.output.clear();

    // kitty flag 1 wins while it is pushed.
    checkKeyOutput(t, 'c', kSdlModCtrl, "\x1b[99;5u");
    checkKeyOutput(t, kSdlKeyReturn, kSdlModShift, "\r");
    checkKeyOutput(t, kSdlKeyTab, kSdlModCtrl | kSdlModShift, "\x1b[9;6u");
    checkKeyOutput(t, kSdlKeyBackspace, kSdlModCtrl, "\x08");

    // Popping the kitty stack hands the same keys back to modifyOtherKeys.
    t.feed("\x1b[<u");
    checkKeyOutput(t, 'c', kSdlModCtrl, "\x1b[27;5;99~");
    checkKeyOutput(t, kSdlKeyReturn, kSdlModShift, "\x1b[27;2;13~");

    // Clearing the level restores the traditional bytes exactly.
    t.feed("\x1b[>4;0m");
    checkKeyOutput(t, 'c', kSdlModCtrl, "\x03");
    checkKeyOutput(t, 'i', kSdlModCtrl, "\x09");
    checkKeyOutput(t, 'j', kSdlModCtrl, "\x0a");
    checkKeyOutput(t, 'm', kSdlModCtrl, "\x0d");
    checkKeyOutput(t, kSdlKeyBackspace, kSdlModCtrl, "\x08");
    checkKeyOutput(t, kSdlKeyReturn, kSdlModCtrl, "\x0d");
    checkKeyOutput(t, '/', kSdlModCtrl, "\x1f");
    checkKeyOutput(t, kSdlKeyTab, kSdlModShift, "\x1b[Z");

    // Host control bytes bypass the protocols: clear-screen's Ctrl+L must
    // stay 0x0C even while kitty flag 1 is active.
    t.feed("\x1b[>1u");
    t.output.clear();
    t.engine.sendControlByte(0x0C);
    CHECK_EQ_STR(t.output, "\x0c");
}

void testKeyboardProtocolAltScreen() {
    Engine t;
    CHECK(t.init(20, 3));
    enableKittyKeyboard(t);
    t.feed("\x1b[>4;2m");
    t.output.clear();
    checkKeyOutput(t, 'c', kSdlModCtrl, "\x1b[99;5u");

    // Entering the alternate buffer shows its own, empty stack while the
    // terminal-wide modifyOtherKeys level keeps applying.
    t.feed("\x1b[?1049h");
    CHECK(t.engine.modes().altScreen);
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");
    checkKeyOutput(t, 'c', kSdlModCtrl, "\x1b[27;5;99~");

    // Pushing twice in the alternate buffer leaves the primary stack alone.
    t.feed("\x1b[>1u");
    t.feed("\x1b[>0u");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");

    t.feed("\x1b[?1049l");
    CHECK(!t.engine.modes().altScreen);
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?1u");
    checkKeyOutput(t, 'c', kSdlModCtrl, "\x1b[99;5u");

    // One pop empties the primary stack; the alternate stack did not leak in.
    t.feed("\x1b[<u");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");
    checkKeyOutput(t, 'c', kSdlModCtrl, "\x1b[27;5;99~");
}

void testKeyboardProtocolsReset() {
    Engine t;
    CHECK(t.init(20, 3));
    enableKittyKeyboard(t);
    t.feed("\x1b[>4;2m");
    t.output.clear();
    checkKeyOutput(t, 'c', kSdlModCtrl, "\x1b[99;5u");

    // init() tears the engine down and starts from a clean protocol state.
    CHECK(t.init(20, 3));
    t.output.clear();
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");
    checkKeyOutput(t, 'c', kSdlModCtrl, "\x03");
    checkKeyOutput(t, kSdlKeyReturn, kSdlModShift, "\x1b[13;2u");
}

void testKeyboardProtocolsSplitFeeds() {
    Engine t;
    CHECK(t.init(20, 3));

    // Push, pop and set split across writes.
    t.feed("\x1b[>");
    t.feed("1u");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?1u");
    t.feed("\x1b[<");
    t.feed("u");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");
    t.feed("\x1b[=");
    t.feed("1;1u");
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?1u");

    // The query may be cut anywhere: after the ESC, after "ESC [" or after
    // the leader.
    t.output.clear();
    t.feed("\x1b");
    t.feed("[?u");
    CHECK_EQ_STR(t.output, "\x1b[?1u");
    t.output.clear();
    t.feed("\x1b[");
    t.feed("?");
    t.feed("u");
    CHECK_EQ_STR(t.output, "\x1b[?1u");
    t.output.clear();

    // A '?' form with parameters belongs to libvterm; holding the first half
    // of it must not swallow the rest.
    t.feed("\x1b[?1049");
    t.feed("h");
    CHECK(t.engine.modes().altScreen);
    CHECK_EQ_STR(feedReply(t, "\x1b[?u"), "\x1b[?0u");

    // modifyOtherKeys split before its command byte. The primary kitty stack
    // is popped first so the level is what decides the encoding.
    t.feed("\x1b[?1049l");
    t.feed("\x1b[<u");
    t.feed("\x1b[>4;2");
    t.feed("m");
    t.output.clear();
    checkKeyOutput(t, kSdlKeyReturn, kSdlModShift, "\x1b[27;2;13~");
}

void testRowSpanLiveRows() {
    Engine t;
    CHECK(t.init(6, 2));
    t.feed("abc\r\ndef");

    for (int y = 0; y < t.engine.rows(); ++y) {
        checkRowMatchesCells(t, y);
    }

    // Both rows are materialised at exactly cols(), with unused cells blank.
    const std::span<const Cell> first = t.engine.row(0);
    CHECK(first.size() == 6);
    CHECK(first[0].cp == 'a');
    CHECK(first[2].cp == 'c');
    CHECK(sameCell(first[5], Cell{}));
}

void testRowSpanHistoryAndWide() {
    Engine t;
    CHECK(t.init(8, 2));
    t.feed("ab\r\n你好\r\nx");
    CHECK(t.engine.historyLines() == 1);
    t.engine.scrollUp(99);
    CHECK(t.engine.scrollOffset() == 1);

    // Display row 0 is the history line "ab". History trims trailing blanks,
    // so row() pads it back to exactly cols().
    const std::span<const Cell> hist = t.engine.row(0);
    CHECK(hist.size() == 8);
    const std::vector<Cell> histCopy(hist.begin(), hist.end());
    CHECK(histCopy[0].cp == 'a');
    CHECK(histCopy[1].cp == 'b');
    for (size_t x = 2; x < histCopy.size(); ++x) {
        CHECK(sameCell(histCopy[x], Cell{}));
    }
    checkRowMatchesCells(t, 0);

    // Display row 1 is the live grid row holding the wide characters.
    const std::span<const Cell> live = t.engine.row(1);
    CHECK(live.size() == 8);
    const std::vector<Cell> liveCopy(live.begin(), live.end());
    CHECK(liveCopy[0].cp == 0x4F60);
    CHECK(liveCopy[0].width() == 2);
    CHECK(liveCopy[1].isWideRight());
    CHECK(liveCopy[2].cp == 0x597D);
    CHECK(liveCopy[2].width() == 2);
    CHECK(liveCopy[3].isWideRight());
    CHECK(sameCell(liveCopy[4], Cell{}));
    checkRowMatchesCells(t, 1);

    // Scrolling back to the live view refreshes the same display rows.
    t.engine.scrollDown(99);
    CHECK(t.engine.scrollOffset() == 0);
    checkRowMatchesCells(t, 0);
    checkRowMatchesCells(t, 1);
}

void testRowSpanOutOfRangeAndRefresh() {    Engine t;
    CHECK(t.init(5, 2));
    CHECK(t.engine.row(-1).empty());
    CHECK(t.engine.row(t.engine.rows()).empty());
    CHECK(t.engine.row(t.engine.rows() + 100).empty());

    // An engine that never initialised has no rows to expose.
    VTermEngine empty;
    CHECK(empty.row(0).empty());

    t.feed("abc");
    const std::span<const Cell> before = t.engine.row(0);
    CHECK(before.size() == 5);
    CHECK(before[0].cp == 'a');
    CHECK(sameCell(before[4], Cell{}));

    // The span is valid for immediate use; the next row() call yields the
    // updated contents after engine mutation.
    t.feed("\rZ");
    const std::span<const Cell> after = t.engine.row(0);
    CHECK(after.size() == 5);
    CHECK(after[0].cp == 'Z');
    CHECK(after[1].cp == 'b');
    CHECK(after[2].cp == 'c');
    CHECK(sameCell(after[3], Cell{}));
}

void testSearchAsciiCaseInsensitive() {
    Engine t;
    CHECK(t.init(20, 3));
    t.feed("Foo foo FOO");

    const std::vector<SearchMatch> upper = t.engine.search("FOO");
    CHECK(upper.size() == 3);
    if (upper.size() == 3) {
        CHECK(upper[0].row == 0 && upper[0].startCol == 0 &&
              upper[0].endCol == 2 && upper[0].endRow == 0);
        CHECK(upper[1].row == 0 && upper[1].startCol == 4 &&
              upper[1].endCol == 6 && upper[1].endRow == 0);
        CHECK(upper[2].row == 0 && upper[2].startCol == 8 &&
              upper[2].endCol == 10 && upper[2].endRow == 0);
    }
    const std::vector<SearchMatch> lower = t.engine.search("foo");
    CHECK(lower.size() == 3);
    CHECK(lower.size() == 3 && lower[1].startCol == 4);

    // Non-ASCII compares exactly: uppercase and lowercase umlauts differ.
    t.feed("\r\n\xC3\x84");  // Ä
    CHECK(t.engine.search("\xC3\xA4").empty());  // ä
    const std::vector<SearchMatch> umlaut = t.engine.search("\xC3\x84");
    CHECK(umlaut.size() == 1);
    if (umlaut.size() == 1) {
        CHECK(umlaut[0].row == 1 && umlaut[0].endRow == 1);
    }

    // Empty query (and an engine that never initialised) has no matches.
    CHECK(t.engine.search("").empty());
    VTermEngine empty;
    CHECK(empty.search("a").empty());
}

void testSearchWideCells() {
    Engine t;
    CHECK(t.init(10, 2));
    t.feed("\xE4\xBD\xA0" "a" "\xE5\xA5\xBD");  // 你a好: wide, narrow, wide
    CHECK(t.engine.cell(0, 0).width() == 2);
    CHECK(t.engine.cell(1, 0).isWideRight());
    CHECK(t.engine.cell(2, 0).cp == 'a');
    CHECK(t.engine.cell(3, 0).cp == 0x597D);

    // 你 covers columns 0..1, 好 covers 3..4. A match never starts on the
    // wide right half (column 1 or 4).
    const std::vector<SearchMatch> wide = t.engine.search("\xE4\xBD\xA0");
    CHECK(wide.size() == 1);
    if (wide.size() == 1) {
        CHECK(wide[0].startCol == 0 && wide[0].endCol == 1);
        CHECK(wide[0].endRow == wide[0].row);
    }
    const std::vector<SearchMatch> pair =
        t.engine.search("a" "\xE5\xA5\xBD");
    CHECK(pair.size() == 1);
    if (pair.size() == 1) {
        CHECK(pair[0].startCol == 2 && pair[0].endCol == 4);
        CHECK(pair[0].endRow == pair[0].row);
    }
    const std::vector<SearchMatch> last = t.engine.search("\xE5\xA5\xBD");
    CHECK(last.size() == 1);
    if (last.size() == 1) {
        CHECK(last[0].startCol == 3 && last[0].endCol == 4);
        CHECK(last[0].endRow == last[0].row);
    }
}

void testSearchDoesNotCrossHardBreaks() {
    Engine t;
    CHECK(t.init(10, 3));
    t.feed("ab\r\ncd");
    // A hard line break ends the logical line: the tail of one row never joins
    // the next row's head.
    CHECK(t.engine.search("bc").empty());
    CHECK(t.engine.search("b").size() == 1);
    CHECK(t.engine.search("c").size() == 1);

    // Blanks before a hard break belong to the first row only, so a query must
    // not step over the break to reach the next row.
    Engine padded;
    CHECK(padded.init(4, 3));
    padded.feed("ab  \r\ncd");
    CHECK(!padded.engine.rowWrapped(1));
    CHECK(padded.engine.search("ab  cd").empty());
}

void testSearchCrossesSoftWrap() {
    Engine t;
    CHECK(t.init(4, 3));
    t.feed("abcde");
    CHECK(t.engine.rowWrapped(1));

    // "de" starts in the last column of row 0 and ends in row 1.
    const std::vector<SearchMatch> de = t.engine.search("de");
    CHECK(de.size() == 1);
    if (de.size() == 1) {
        CHECK(de[0].row == 0 && de[0].startCol == 3);
        CHECK(de[0].endRow == 1 && de[0].endCol == 0);
    }

    // A match that starts before the seam and ends after it.
    const std::vector<SearchMatch> bcde = t.engine.search("bcde");
    CHECK(bcde.size() == 1);
    if (bcde.size() == 1) {
        CHECK(bcde[0].row == 0 && bcde[0].startCol == 1);
        CHECK(bcde[0].endRow == 1 && bcde[0].endCol == 0);
    }

    // A hit inside one row of the logical line keeps endRow == row.
    const std::vector<SearchMatch> cd = t.engine.search("cd");
    CHECK(cd.size() == 1);
    if (cd.size() == 1) {
        CHECK(cd[0].row == 0 && cd[0].startCol == 2 && cd[0].endCol == 3);
        CHECK(cd[0].endRow == 0);
    }
}

void testSearchCrossesThreeRows() {
    Engine t;
    CHECK(t.init(4, 4));
    t.feed("abcdefghij");
    CHECK(t.engine.rowWrapped(1));
    CHECK(t.engine.rowWrapped(2));

    // Row 0 "abcd", row 1 "efgh", row 2 "ij": the hit starts in row 0 and ends
    // in row 2.
    const std::vector<SearchMatch> match = t.engine.search("cdefghij");
    CHECK(match.size() == 1);
    if (match.size() == 1) {
        CHECK(match[0].row == 0 && match[0].startCol == 2);
        CHECK(match[0].endRow == 2 && match[0].endCol == 1);
    }
}

void testSearchKeepsSeamBlanks() {
    Engine t;
    CHECK(t.init(5, 3));
    t.feed("ab   cd");
    CHECK(t.engine.rowWrapped(1));

    // The blanks that filled row 0 before the soft wrap stay in the logical
    // line; the query may match across them.
    const std::vector<SearchMatch> spaced = t.engine.search("ab   cd");
    CHECK(spaced.size() == 1);
    if (spaced.size() == 1) {
        CHECK(spaced[0].row == 0 && spaced[0].startCol == 0);
        CHECK(spaced[0].endRow == 1 && spaced[0].endCol == 1);
    }
    CHECK(t.engine.search("abcd").empty());

    // Once the line scrolls into history its trailing blanks are trimmed in
    // storage; the seam is padded back for the cross-row match.
    t.feed("\r\n\r\n\r\n");
    CHECK(t.engine.historyLines() == 2);
    const std::vector<SearchMatch> historical = t.engine.search("ab   cd");
    CHECK(historical.size() == 1);
    if (historical.size() == 1) {
        CHECK(historical[0].row == 0 && historical[0].startCol == 0);
        CHECK(historical[0].endRow == 1 && historical[0].endCol == 1);
    }
}

void testSearchAcrossHistoryBoundary() {
    Engine t;
    CHECK(t.init(4, 3));
    t.feed("abcdefgh");
    CHECK(t.engine.rowWrapped(1));
    // One scroll pushes row 0 "abcd" into history; the first live row is its
    // continuation "efgh".
    t.feed("\r\n\r\n");
    CHECK(t.engine.historyLines() == 1);
    CHECK(t.engine.rowWrapped(0));

    const std::vector<SearchMatch> match = t.engine.search("cdef");
    CHECK(match.size() == 1);
    if (match.size() == 1) {
        CHECK(match[0].row == 0 && match[0].startCol == 2);
        CHECK(match[0].endRow == 1 && match[0].endCol == 1);
    }
}

void testSearchWideCellsAcrossWrap() {
    Engine t;
    CHECK(t.init(4, 3));
    t.feed("ab\xE4\xBD\xA0\xE5\xA5\xBD");  // ab你 then 好 wraps
    CHECK(t.engine.rowWrapped(1));
    CHECK(t.engine.cell(0, 1).cp == 0x597D);
    CHECK(t.engine.cell(1, 1).isWideRight());

    // 你 sits in row 0 and 好 in row 1: the hit ends on the wide right half.
    const std::vector<SearchMatch> pair =
        t.engine.search("\xE4\xBD\xA0\xE5\xA5\xBD");
    CHECK(pair.size() == 1);
    if (pair.size() == 1) {
        CHECK(pair[0].row == 0 && pair[0].startCol == 2);
        CHECK(pair[0].endRow == 1 && pair[0].endCol == 1);
    }

    // A wide glyph is still only found on its left half.
    const std::vector<SearchMatch> last = t.engine.search("\xE5\xA5\xBD");
    CHECK(last.size() == 1);
    if (last.size() == 1) {
        CHECK(last[0].row == 1 && last[0].startCol == 0 &&
              last[0].endCol == 1);
        CHECK(last[0].endRow == 1);
    }
}

void testSearchOverlappingMatches() {
    Engine t;
    CHECK(t.init(5, 2));
    t.feed("aaa");
    const std::vector<SearchMatch> matches = t.engine.search("aa");
    CHECK(matches.size() == 2);
    if (matches.size() == 2) {
        CHECK(matches[0].row == 0 && matches[0].startCol == 0 &&
              matches[0].endCol == 1 && matches[0].endRow == 0);
        CHECK(matches[1].row == 0 && matches[1].startCol == 1 &&
              matches[1].endCol == 2 && matches[1].endRow == 0);
    }
}

void testSearchHistoryAndLiveRows() {
    Engine t;
    CHECK(t.init(10, 3));
    t.feed("one\r\ntwo\r\nthree\r\nfour");
    CHECK(t.engine.historyLines() == 1);

    // Absolute rows: 0 = oldest history line, historyLines() = first live row.
    const std::vector<SearchMatch> two = t.engine.search("two");
    CHECK(two.size() == 1);
    if (two.size() == 1) {
        CHECK(two[0].row == 1 && two[0].endRow == 1);
    }

    const std::vector<SearchMatch> three = t.engine.search("three");
    CHECK(three.size() == 1);
    if (three.size() == 1) {
        CHECK(three[0].row == 2);
        CHECK(three[0].startCol == 0 && three[0].endCol == 4);
        CHECK(three[0].endRow == 2);
    }

    const std::vector<SearchMatch> four = t.engine.search("four");
    CHECK(four.size() == 1);
    if (four.size() == 1) {
        CHECK(four[0].row == 3 && four[0].endRow == 3);
    }

    // Results are top-to-bottom, left-to-right and independent of the current
    // scroll offset.
    t.engine.scrollUp(2);
    const std::vector<SearchMatch> all = t.engine.search("o");
    CHECK(all.size() == 3);
    if (all.size() == 3) {
        CHECK(all[0].row == 0 && all[0].startCol == 0);  // one
        CHECK(all[1].row == 1 && all[1].startCol == 2);  // two
        CHECK(all[2].row == 3 && all[2].startCol == 1);  // four
        CHECK(all[0].endRow == 0 && all[1].endRow == 1 &&
              all[2].endRow == 3);
    }
}

void testSearchRevealRow() {
    Engine t;
    CHECK(t.init(10, 3));
    for (int i = 0; i <= 20; ++i) {
        t.feed(std::to_string(i));
        if (i < 20) t.feed("\r\n");
    }
    CHECK(t.engine.historyLines() == 18);

    // Oldest line: the viewport cannot scroll further up.
    t.engine.revealRow(0);
    CHECK(t.engine.scrollOffset() == 18);
    CHECK_EQ_STR(t.row(0), "0");

    // A history row in the middle is centred: rows/2 == 1 line above it.
    t.engine.revealRow(9);
    CHECK(t.engine.scrollOffset() == 10);
    CHECK_EQ_STR(t.row(1), "9");

    // The first live row is reachable and leaves one line above it.
    t.engine.revealRow(18);
    CHECK(t.engine.scrollOffset() == 1);
    CHECK_EQ_STR(t.row(1), "18");

    // The newest live row anchors the live screen at the bottom.
    t.engine.revealRow(20);
    CHECK(t.engine.scrollOffset() == 0);
    CHECK_EQ_STR(t.row(2), "20");

    // Out-of-range rows clamp instead of under/overflowing.
    t.engine.revealRow(-100);
    CHECK(t.engine.scrollOffset() == 18);
    t.engine.revealRow(1000);
    CHECK(t.engine.scrollOffset() == 0);

    // Revealing through history refreshes damage exactly like a user scroll;
    // a reveal that changes nothing leaves both damage and generation alone.
    t.engine.clearDamage();
    const uint64_t gen = t.engine.damageGeneration();
    t.engine.revealRow(0);
    CHECK(t.engine.scrollOffset() == 18);
    CHECK(t.engine.anyDirty());
    CHECK(t.engine.damageGeneration() > gen);

    t.engine.scrollToBottom();
    t.engine.clearDamage();
    const uint64_t gen2 = t.engine.damageGeneration();
    t.engine.revealRow(20);
    CHECK(t.engine.scrollOffset() == 0);
    CHECK(!t.engine.anyDirty());
    CHECK(t.engine.damageGeneration() == gen2);
}

void testSetScrollOffset() {
    Engine t;
    CHECK(t.init(10, 3));
    t.feed("1\r\n2\r\n3\r\n4\r\n5");
    CHECK(t.engine.historyLines() == 2);

    t.engine.clearDamage();
    const uint64_t gen = t.engine.damageGeneration();
    t.engine.setScrollOffset(1);
    CHECK(t.engine.scrollOffset() == 1);
    CHECK_EQ_STR(t.row(0), "2");
    CHECK(t.engine.anyDirty());
    CHECK(t.engine.damageGeneration() > gen);

    // Setting the same offset is a no-op: no damage, no generation bump.
    t.engine.clearDamage();
    const uint64_t gen2 = t.engine.damageGeneration();
    t.engine.setScrollOffset(1);
    CHECK(t.engine.scrollOffset() == 1);
    CHECK(!t.engine.anyDirty());
    CHECK(t.engine.damageGeneration() == gen2);

    // Clamped to [0, historyLines()].
    t.engine.setScrollOffset(99);
    CHECK(t.engine.scrollOffset() == 2);
    CHECK_EQ_STR(t.row(0), "1");
    t.engine.setScrollOffset(-99);
    CHECK(t.engine.scrollOffset() == 0);
    CHECK_EQ_STR(t.row(0), "3");

    // The alternate screen has no scrollback view: the offset is forced to 0
    // and stays there.
    t.feed("\x1b[?1049h");
    CHECK(t.engine.modes().altScreen);
    t.engine.clearDamage();
    const uint64_t altGen = t.engine.damageGeneration();
    t.engine.setScrollOffset(2);
    CHECK(t.engine.scrollOffset() == 0);
    CHECK(!t.engine.anyDirty());
    CHECK(t.engine.damageGeneration() == altGen);

    // Leaving the alternate screen restores the scrollback view.
    t.feed("\x1b[?1049l");
    t.engine.setScrollOffset(2);
    CHECK(t.engine.scrollOffset() == 2);
    CHECK(t.engine.anyDirty());
}

void testSearchResultLimit() {
    Engine t;
    CHECK(t.init(4, 2, 4u << 20));
    // Four "a" codepoints per row -> four overlapping matches per row. Far
    // more than the cap, so the scan must stop at kMaxSearchMatches.
    for (int i = 0; i < 3000; ++i) t.feed("aaaa\r\n");
    const std::vector<SearchMatch> matches = t.engine.search("a");
    CHECK(matches.size() == kMaxSearchMatches);
}

void testSearchResultLimitAcrossWraps() {
    Engine t;
    CHECK(t.init(4, 2, 4u << 20));
    // No hard breaks: one very long logical line. The cap still stops the
    // scan while the line is being searched.
    for (int i = 0; i < 3000; ++i) t.feed("aaaa");
    CHECK(t.engine.rowWrapped(1));
    const std::vector<SearchMatch> matches = t.engine.search("a");
    CHECK(matches.size() == kMaxSearchMatches);
    CHECK(!matches.empty() && matches.front().row == 0);
}

void testGraphemeClusterLive() {
    Engine t;
    CHECK(t.init(10, 3));
    // "e" + U+0301 in one write: libvterm merges the mark into the base cell.
    t.feed("e\xCC\x81X");

    // The base codepoint is unchanged, so search/selection/URL keep working.
    CHECK(t.engine.cell(0, 0).cp == 'e');
    checkCluster(t, 0, 0, {'e', 0x0301});
    CHECK(t.engine.cell(1, 0).cp == 'X');
    CHECK(t.engine.cellCluster(1, 0).empty());  // plain cell
    CHECK(t.engine.cellCluster(9, 0).empty());  // blank cell
    CHECK(t.engine.cellCluster(0, 2).empty());  // blank row

    // Nothing is reported out of range.
    CHECK(t.engine.cellCluster(-1, 0).empty());
    CHECK(t.engine.cellCluster(10, 0).empty());
    CHECK(t.engine.cellCluster(0, -1).empty());
    CHECK(t.engine.cellCluster(0, 3).empty());

    // Copying the line keeps the mark with its base.
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 2, 0), "e\xCC\x81X");

    // A row()/cell() call must neither drop the entry nor corrupt it.
    CHECK(t.engine.row(0).size() == 10);
    checkCluster(t, 0, 0, {'e', 0x0301});
    CHECK(t.engine.cell(0, 0).cp == 'e');
    checkCluster(t, 0, 0, {'e', 0x0301});

    // Multiple marks stay in order.
    t.feed("\r\n" "a\xCC\x88\xCC\x81");
    checkCluster(t, 0, 1, {'a', 0x0308, 0x0301});
}

void testGraphemeClusterWideCells() {
    Engine t;
    CHECK(t.init(10, 2));
    t.feed("\xE4\xBD\xA0\xCC\x81");  // wide 你 + combining acute

    CHECK(t.engine.cell(0, 0).width() == 2);
    CHECK(t.engine.cell(0, 0).cp == 0x4F60);
    CHECK(t.engine.cell(1, 0).isWideRight());
    // The cluster belongs to the base cell; the right half never reports one.
    checkCluster(t, 0, 0, {0x4F60, 0x0301});
    CHECK(t.engine.cellCluster(1, 0).empty());

    // Same answer after the row has been materialised through row().
    CHECK(t.engine.row(0).size() == 10);
    checkCluster(t, 0, 0, {0x4F60, 0x0301});
    CHECK(t.engine.cellCluster(1, 0).empty());
}

void testGraphemeClusterZwj() {
    Engine t;
    CHECK(t.init(10, 2));
    // 👩 (U+1F469) + ZWJ + 💻 (U+1F4BB). libvterm groups a cell's codepoints up
    // to the first non-combining one, and a ZWJ counts as combining, so the
    // joiner stays with the first emoji while the second emoji starts its own
    // wide cell. cellCluster() therefore reports [👩, ZWJ] for the base cell.
    t.feed("\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x92\xBB");

    checkCluster(t, 0, 0, {0x1F469, 0x200D});
    CHECK(t.engine.cell(0, 0).width() == 2);
    CHECK(t.engine.cellCluster(1, 0).empty());
    CHECK(t.engine.cell(2, 0).cp == 0x1F4BB);
    CHECK(t.engine.cellCluster(2, 0).empty());
    CHECK(t.engine.cellCluster(3, 0).empty());
}

void testGraphemeClusterInvalidation() {
    Engine t;
    CHECK(t.init(10, 3));
    t.feed("e\xCC\x81");
    checkCluster(t, 0, 0, {'e', 0x0301});

    // A resize drops the side cache; the cluster is read back from libvterm
    // and must still be there.
    t.engine.row(0);  // warm the row scan state
    t.engine.resize(10, 4);
    CHECK(t.engine.rows() == 4);
    checkCluster(t, 0, 0, {'e', 0x0301});

    // A feed invalidates: the old entry must not be attributed to the new cell.
    t.feed("\rZ");
    CHECK(t.engine.cell(0, 0).cp == 'Z');
    CHECK(t.engine.cellCluster(0, 0).empty());

    // Scrolling moves the viewport, not the text: after the absolute-row keys
    // are dropped the cluster is rebuilt from the pushed history line.
    Engine s;
    CHECK(s.init(6, 2));
    s.feed("e\xCC\x81\r\nb\r\nc");
    CHECK(s.engine.historyLines() == 1);
    s.engine.scrollUp(1);
    checkCluster(s, 0, 0, {'e', 0x0301});
    s.engine.scrollToBottom();
    CHECK(s.engine.cell(0, 0).cp == 'b');  // the cluster line is above
    CHECK(s.engine.cellCluster(0, 0).empty());
    s.engine.scrollUp(1);
    checkCluster(s, 0, 0, {'e', 0x0301});

    // The alternate screen has its own (blank) buffer: no primary clusters.
    Engine alt;
    CHECK(alt.init(10, 2));
    alt.feed("e\xCC\x81");
    checkCluster(alt, 0, 0, {'e', 0x0301});
    alt.feed("\x1b[?1049h");
    CHECK(alt.engine.modes().altScreen);
    CHECK(alt.engine.cellCluster(0, 0).empty());
    alt.feed("\x1b[?1049l");
    CHECK(!alt.engine.modes().altScreen);
    checkCluster(alt, 0, 0, {'e', 0x0301});
}

void testGraphemeClusterHistory() {
    Engine t;
    CHECK(t.init(6, 2));
    t.feed("e\xCC\x81\r\nb\r\nc");
    CHECK(t.engine.historyLines() == 1);

    // The line scrolled out of the grid; the cluster travelled with it.
    t.engine.scrollUp(1);
    CHECK(t.engine.scrollOffset() == 1);
    checkCluster(t, 0, 0, {'e', 0x0301});
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 0, 0), "e\xCC\x81");
    CHECK(t.engine.row(0)[0].cp == 'e');

    // Back on the live screen the cluster line is above; scrolling up again
    // rebuilds the same answer from the stored history line.
    t.engine.scrollToBottom();
    CHECK(t.engine.cell(0, 0).cp == 'b');
    CHECK(t.engine.cellCluster(0, 0).empty());
    t.engine.scrollUp(1);
    checkCluster(t, 0, 0, {'e', 0x0301});
}

// The live cluster cache is capped (4096 entries). Taking the cellCluster()
// path first fills the cache and marks the row as clustered; a later row()
// materialisation inserts nothing because the cap is already reached. It must
// still keep the row's "has clusters" bit, otherwise the entries the first
// scan stored become unreachable even though they are still in the map.
void testGraphemeClusterCacheCap() {
    constexpr int kCols = 4200;  // > 4096 cached clusters in one row
    Engine t;
    CHECK(t.init(kCols, 2));

    std::string line;
    line.reserve(static_cast<size_t>(kCols) * 3);
    for (int i = 0; i < kCols; ++i) line += "e\xCC\x81";
    t.feed(line);

    // The first touch scans until the cap is hit and stores columns 0..4095.
    checkCluster(t, 0, 0, {'e', 0x0301});

    // Materialising the same row cannot add entries, but the earlier ones
    // must stay visible through cellCluster().
    CHECK(t.engine.row(0).size() == static_cast<size_t>(kCols));
    checkCluster(t, 0, 0, {'e', 0x0301});
    checkCluster(t, 4095, 0, {'e', 0x0301});

    // A column past the cap still renders as its base codepoint alone.
    CHECK(t.engine.cell(kCols - 1, 0).cp == 'e');
    CHECK(t.engine.cellCluster(kCols - 1, 0).empty());
}

std::string base64Encode(const std::vector<uint8_t>& bytes) {
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < bytes.size(); i += 3) {
        const uint32_t group = (static_cast<uint32_t>(bytes[i]) << 16) |
                               (static_cast<uint32_t>(bytes[i + 1]) << 8) |
                               static_cast<uint32_t>(bytes[i + 2]);
        out.push_back(kTable[(group >> 18) & 0x3F]);
        out.push_back(kTable[(group >> 12) & 0x3F]);
        out.push_back(kTable[(group >> 6) & 0x3F]);
        out.push_back(kTable[group & 0x3F]);
    }
    const size_t remaining = bytes.size() - i;
    if (remaining == 1) {
        const uint32_t group = static_cast<uint32_t>(bytes[i]) << 16;
        out.push_back(kTable[(group >> 18) & 0x3F]);
        out.push_back(kTable[(group >> 12) & 0x3F]);
        out += "==";
    } else if (remaining == 2) {
        const uint32_t group = (static_cast<uint32_t>(bytes[i]) << 16) |
                               (static_cast<uint32_t>(bytes[i + 1]) << 8);
        out.push_back(kTable[(group >> 18) & 0x3F]);
        out.push_back(kTable[(group >> 12) & 0x3F]);
        out.push_back(kTable[(group >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

void feedKittyImage(Engine& t, std::string_view control,
                    const std::vector<uint8_t>& pixels) {
    std::string sequence = "\x1b_G";
    sequence += control;
    sequence += ';';
    sequence += base64Encode(pixels);
    sequence += "\x1b\\";
    t.feed(sequence);
}

void testKittyGraphics() {
    Engine t;
    CHECK(t.init(20, 6));
    t.engine.setCellPixelSize(8, 16);
    t.feed("ab");

    const std::vector<uint8_t> pixels = {255, 0, 0, 0, 255, 0};
    feedKittyImage(t, "f=24,s=2,v=1,i=42,a=T", pixels);

    const std::span<const GraphicPlacement> placements = t.engine.graphics();
    CHECK(placements.size() == 1);
    if (!placements.empty()) {
        const GraphicPlacement& placement = placements[0];
        CHECK(placement.valid);
        CHECK(placement.imageId == 42);
        // The cursor was at column 2 when the APC ended.
        CHECK(placement.x == 2);
        CHECK(placement.y == 0);
        CHECK(placement.cols == 1);
        CHECK(placement.rows == 1);
    }

    const GraphicImage* image = t.engine.graphic(42);
    CHECK(image != nullptr);
    if (image) {
        CHECK(image->width == 2);
        CHECK(image->height == 1);
        CHECK(image->rgba.size() == 8);
        CHECK(image->rgba[0] == 255 && image->rgba[1] == 0 &&
              image->rgba[2] == 0 && image->rgba[3] == 255);
        CHECK(image->rgba[7] == 255);
    }
    CHECK(t.engine.graphic(999) == nullptr);

    // ED clears placements and also releases the now-unreferenced image.
    t.feed("\x1b[2J");
    CHECK(t.engine.graphics().empty());
    CHECK(t.engine.graphic(42) == nullptr);

    // Deleting the image removes it from the view too.
    t.feed("\x1b_Ga=d,d=i,i=42\x1b\\");
    CHECK(t.engine.graphic(42) == nullptr);
    CHECK(t.engine.graphics().empty());
}

// An APC aborted by CAN/SUB ends without a final fragment. The engine must
// forward libvterm's initial flag so the next kitty sequence starts clean
// instead of being decoded as stale-prefix + new payload.
void testKittyGraphicsAbortedApc() {
    Engine t;
    CHECK(t.init(20, 6));
    t.engine.setCellPixelSize(8, 16);

    t.feed("\x1b_Gf=32,s=1,v=1,i=70;AAAA");  // truncated APC
    t.feed("\x18");                          // CAN aborts the string

    const std::vector<uint8_t> pixel = {9, 8, 7, 255};
    feedKittyImage(t, "a=T,f=32,s=1,v=1,i=71", pixel);

    CHECK(t.engine.graphic(70) == nullptr);
    CHECK(t.engine.graphic(71) != nullptr);
    CHECK(t.engine.graphics().size() == 1);
    if (!t.engine.graphics().empty()) {
        CHECK(t.engine.graphics()[0].imageId == 71);
    }
}

// ScreenView::graphicsEpoch() identifies the engine instance, not its address:
// every construction takes a fresh process-wide value. The painter keys its
// texture cache on it, so a closed tab's restarted image ids/serials cannot
// alias textures cached for a new engine that happens to land at the same
// address.
void testGraphicsEpochIdentity() {
    Engine first;
    Engine second;
    CHECK(first.engine.graphicsEpoch() != 0);
    CHECK(second.engine.graphicsEpoch() != 0);
    CHECK(first.engine.graphicsEpoch() != second.engine.graphicsEpoch());

    // The epoch belongs to the engine instance: initialising or resizing the
    // same engine must not change it.
    const uint64_t epoch = first.engine.graphicsEpoch();
    CHECK(first.init(10, 2));
    CHECK(first.engine.graphicsEpoch() == epoch);
    first.engine.resize(20, 4);
    CHECK(first.engine.graphicsEpoch() == epoch);
}

void testSixelGraphics() {
    Engine t;
    CHECK(t.init(20, 6));
    t.engine.setCellPixelSize(8, 16);
    t.feed("xy");

    t.feed("\x1bPq#1;2;100;0;0#1~\x1b\\");

    const std::span<const GraphicPlacement> placements = t.engine.graphics();
    CHECK(placements.size() == 1);
    uint32_t id = 0;
    if (!placements.empty()) {
        id = placements[0].imageId;
        CHECK(placements[0].x == 2);
        CHECK(placements[0].y == 0);
        CHECK(placements[0].cols == 1);
        CHECK(placements[0].rows == 1);
    }
    const GraphicImage* image = t.engine.graphic(id);
    CHECK(image != nullptr);
    if (image) {
        CHECK(image->width == 1);
        CHECK(image->height == 6);
        CHECK(image->rgba.size() == 24);
        CHECK(image->rgba[0] == 255 && image->rgba[1] == 0 &&
              image->rgba[2] == 0 && image->rgba[3] == 255);
        CHECK(image->rgba[23] == 255);
    }
}

void testGraphicsClearing() {
    Engine t;
    CHECK(t.init(20, 6));
    t.engine.setCellPixelSize(8, 16);
    const std::vector<uint8_t> pixel = {1, 2, 3, 255};

    feedKittyImage(t, "f=32,s=1,v=1,i=1,a=T", pixel);
    feedKittyImage(t, "f=32,s=1,v=1,i=2,a=T", pixel);
    CHECK(t.engine.graphics().size() == 2);

    // Alternate screen: placements and the now-unreferenced images belong to
    // the buffer that created them and are released on the switch.
    t.feed("\x1b[?1049h");
    CHECK(t.engine.graphics().empty());
    CHECK(t.engine.graphic(1) == nullptr);
    CHECK(t.engine.graphic(2) == nullptr);
    t.feed("\x1b[?1049l");
    CHECK(t.engine.graphics().empty());

    feedKittyImage(t, "f=32,s=1,v=1,i=3,a=T", pixel);
    CHECK(t.engine.graphics().size() == 1);

    // RIS.
    t.feed("\x1b" "c");
    CHECK(t.engine.graphics().empty());
    CHECK(t.engine.graphic(3) == nullptr);

    feedKittyImage(t, "f=32,s=1,v=1,i=4,a=T", pixel);
    CHECK(t.engine.graphics().size() == 1);

    // Resize: the old cell coordinates no longer describe the grid and the
    // image is unreferenced once its placement is dropped.
    t.engine.resize(21, 7);
    CHECK(t.engine.graphics().empty());
    CHECK(t.engine.graphic(4) == nullptr);
}

// ED/EL in every form must drop placements: v1 clears all of them rather than
// tracking which rectangle was erased, so no image is painted over cleared
// cells.
void testGraphicsPartialEraseClears() {
    const std::string_view sequences[] = {
        "\x1b[J", "\x1b[0J", "\x1b[1J", "\x1b[2J",
        "\x1b[K", "\x1b[0K", "\x1b[1K", "\x1b[2K",
    };
    const std::vector<uint8_t> pixel = {1, 2, 3, 255};

    size_t index = 0;
    for (const std::string_view sequence : sequences) {
        Engine t;
        CHECK(t.init(20, 6));
        t.engine.setCellPixelSize(8, 16);
        feedKittyImage(t, "f=32,s=1,v=1,i=1,a=T", pixel);
        CHECK(t.engine.graphics().size() == 1);

        t.feed(sequence);
        if (!t.engine.graphics().empty()) {
            std::fprintf(stderr,
                         "erase sequence #%zu left %zu placement(s)\n", index,
                         t.engine.graphics().size());
            ++gFailures;
        }
        // The image is released with the placement that referenced it.
        CHECK(t.engine.graphic(1) == nullptr);
        ++index;
    }

    // The same detection survives a sequence split across two writes.
    Engine split;
    CHECK(split.init(20, 6));
    split.engine.setCellPixelSize(8, 16);
    feedKittyImage(split, "f=32,s=1,v=1,i=1,a=T", pixel);
    CHECK(split.engine.graphics().size() == 1);
    split.feed("\x1b");
    split.feed("[1K");
    CHECK(split.engine.graphics().empty());
}

void testGraphicsPlacementCap() {
    Engine t;
    CHECK(t.init(20, 6));
    t.engine.setCellPixelSize(8, 16);
    const std::vector<uint8_t> pixel = {1, 2, 3, 255};

    // Repeated placements of the same image hit the 256-placement cap; the
    // oldest placement is evicted while the image remains referenced.
    for (int i = 0; i < 300; ++i) {
        feedKittyImage(t, "f=32,s=1,v=1,i=1,a=T", pixel);
    }
    const std::span<const GraphicPlacement> placements = t.engine.graphics();
    CHECK(placements.size() == 256);
    CHECK(t.engine.graphic(1) != nullptr);
}

// The per-pane image cap evicts LRU images and removes their placements.
void testGraphicsImageLru() {
    Engine t;
    CHECK(t.init(20, 6));
    t.engine.setCellPixelSize(8, 16);
    const std::vector<uint8_t> pixel = {1, 2, 3, 255};

    for (uint32_t id = 1; id <= 70; ++id) {
        feedKittyImage(t, "f=32,s=1,v=1,i=" + std::to_string(id) + ",a=T",
                       pixel);
    }
    // Default per-pane budget keeps the newest 64 images and their
    // placements; the six oldest were evicted together with their placements.
    CHECK(t.engine.graphics().size() == 64);
    if (!t.engine.graphics().empty()) {
        CHECK(t.engine.graphics().front().imageId == 7);
        CHECK(t.engine.graphics().back().imageId == 70);
    }
    for (uint32_t id = 1; id <= 6; ++id) {
        CHECK(t.engine.graphic(id) == nullptr);
    }
    for (uint32_t id = 7; id <= 70; ++id) {
        CHECK(t.engine.graphic(id) != nullptr);
    }
}

// Scrollback eviction/clear and an explicit release reclaim unreferenced
// images, while referenced placements/image data survive scrolling.
void testGraphicsReleaseOnScrollbackAndReleaseGraphics() {
    {
        Engine t;
        CHECK(t.init(10, 2, 64));
        t.engine.setCellPixelSize(8, 16);
        const std::vector<uint8_t> pixel = {1, 2, 3, 255};

        // Transmit-only image (no placement) is unreferenced once history
        // evicts a line.
        feedKittyImage(t, "f=32,s=1,v=1,i=88", pixel);
        CHECK(t.engine.graphic(88) != nullptr);
        t.feed("\r\n\r\n\r\n\r\n");
        CHECK(t.engine.graphic(88) == nullptr);
    }
    {
        Engine t;
        CHECK(t.init(10, 2));
        t.engine.setCellPixelSize(8, 16);
        const std::vector<uint8_t> pixel = {1, 2, 3, 255};

        // clearScrollback() reclaims an unreferenced image too.
        feedKittyImage(t, "f=32,s=1,v=1,i=89", pixel);
        CHECK(t.engine.graphic(89) != nullptr);
        t.engine.clearScrollback();
        CHECK(t.engine.graphic(89) == nullptr);

        // A placed image stays referenced while scrolling, then releaseGraphics
        // drops both image and placement and announces a repaint.
        feedKittyImage(t, "f=32,s=1,v=1,i=90,a=T", pixel);
        CHECK(t.engine.graphic(90) != nullptr);
        CHECK(t.engine.graphics().size() == 1);
        t.feed("\r\n\r\n\r\n");
        CHECK(t.engine.graphic(90) != nullptr);
        const uint64_t before = t.engine.damageGeneration();
        t.engine.releaseGraphics();
        CHECK(t.engine.graphic(90) == nullptr);
        CHECK(t.engine.graphics().empty());
        CHECK(t.engine.damageGeneration() > before);
    }
}

// A plain text session never stores images and leaves no budget footprint
// behind when it is destroyed.
void testPlainTextSessionNoGraphicsBudget() {
    const size_t bytesBefore = sharedGraphicsBudget().usedBytes();
    const size_t countBefore = sharedGraphicsBudget().imageCount();
    {
        Engine t;
        CHECK(t.init(80, 24));
        t.feed("plain text line\r\nsecond line\r\n");
        CHECK(t.engine.graphics().empty());
        CHECK(t.engine.graphic(1) == nullptr);
        CHECK(sharedGraphicsBudget().usedBytes() == bytesBefore);
        CHECK(sharedGraphicsBudget().imageCount() == countBefore);
    }
    CHECK(sharedGraphicsBudget().usedBytes() == bytesBefore);
    CHECK(sharedGraphicsBudget().imageCount() == countBefore);
}

// --- OSC 133 command marks --------------------------------------------------

// Expects exactly one recorded mark, with the given event, row and exit code.
void checkSingleMark(const Engine& t, MarkEvent event, int row, int exit) {
    const std::span<const CommandMark> marks = t.engine.commandMarks();
    if (marks.size() != 1) {
        std::fprintf(stderr, "%s:%d: expected 1 mark, got %zu\n", __FILE__,
                     __LINE__, marks.size());
        ++gFailures;
        return;
    }
    CHECK(marks[0].event == event);
    CHECK(marks[0].row == row);
    CHECK(marks[0].exitCode == exit);
}

std::string osc133D(int exitCode) {
    return "\x1b]133;D;" + std::to_string(exitCode) + "\x07";
}

// The mark for `event` of `round` (0-based command round in a session of
// A/B/C/D rounds), or a sentinel row of -1 when it is missing.
int markRow(const Engine& t, int round, MarkEvent event) {
    const std::span<const CommandMark> marks = t.engine.commandMarks();
    // Rounds emit their events in order, so the nth mark of a kind is round
    // nth -- provided every round recorded that kind.
    int seen = 0;
    for (const CommandMark& mark : marks) {
        if (mark.event != event) continue;
        if (seen == round) return mark.row;
        ++seen;
    }
    return -1;
}

int markExit(const Engine& t, int round) {
    const std::span<const CommandMark> marks = t.engine.commandMarks();
    int seen = 0;
    for (const CommandMark& mark : marks) {
        if (mark.event != MarkEvent::CommandDone) continue;
        if (seen == round) return mark.exitCode;
        ++seen;
    }
    return -1;
}

int markCol(const Engine& t, int round, MarkEvent event) {
    const std::span<const CommandMark> marks = t.engine.commandMarks();
    int seen = 0;
    for (const CommandMark& mark : marks) {
        if (mark.event != event) continue;
        if (seen == round) return mark.col;
        ++seen;
    }
    return -1;
}

size_t markCount(const Engine& t, MarkEvent event) {
    size_t count = 0;
    for (const CommandMark& mark : t.engine.commandMarks()) {
        if (mark.event == event) ++count;
    }
    return count;
}

// Feeds one command round: prompt markers around `prompt`, a wrapped output
// line ending in `tag`, and a D marker carrying `exit`.
void feedCommandRound(Engine& t, const std::string& prompt,
                      const std::string& tag, int exit) {
    t.feed("\x1b]133;A\x07");
    t.feed(prompt);
    t.feed("\x1b]133;B\x07\x1b]133;C\x07\r\n");
    t.feed(tag);
    t.feed("\r\n");
    t.feed(osc133D(exit));
}

// Scrolls until grid row 0 starts a logical line. libvterm's reflow has a
// pre-existing out-of-bounds read when a soft-wrapped line straddles the
// history boundary (grid row 0 is a continuation row): resize_buffer() then
// walks its line grouping up to row -1 and copies cells from before the old
// grid. third_party is not patched here; a shell prompt at the boundary
// produces exactly this settled state, so the test arranges it.
void settleWrapBoundary(Engine& t) {
    for (int i = 0; i < 64 && t.engine.rowWrapped(0); ++i) {
        t.feed("\r\n");
    }
}

// The row where `text` currently lives, or -1 when it is not on screen.
int rowOfText(const Engine& t, const std::string& text) {
    const std::vector<SearchMatch> matches = t.engine.search(text);
    return matches.empty() ? -1 : matches.front().row;
}

void testCommandMarksRecordEvents() {
    Engine t;
    CHECK(t.init(20, 4));
    CHECK(t.engine.commandMarks().empty());

    // A/B/C share the prompt row; the chunked D lands on the next row.
    t.feed("\x1b]133;A\x07PROMPT1$");
    t.feed("\x1b]133;B\x07");
    t.feed("\x1b]133;C\x07\r\n");
    t.feed("\x1b]133;D;");
    t.feed("4");
    t.feed("2\x07");
    CHECK(markRow(t, 0, MarkEvent::PromptStart) == 0);
    CHECK(markRow(t, 0, MarkEvent::PromptEnd) == 0);
    CHECK(markRow(t, 0, MarkEvent::CommandStart) == 0);
    CHECK(markRow(t, 0, MarkEvent::CommandDone) == 1);
    CHECK(markExit(t, 0) == 42);
    CHECK(t.engine.commandMarks().size() == 4);

    // A second round; D without an exit code means success.
    t.feed("\r\n\x1b]133;A\x07PROMPT2$\x1b]133;B\x07\x1b]133;C\x07\r\n");
    t.feed("done");
    t.feed(osc133D(0));
    CHECK(markRow(t, 1, MarkEvent::PromptStart) == 2);
    CHECK(markRow(t, 1, MarkEvent::CommandDone) == 3);
    CHECK(markExit(t, 1) == 0);
    CHECK(t.engine.commandMarks().size() == 8);

    // Marks are anchored in the absolute-row space, so scrolling the content
    // into history does not move them.
    t.feed("\r\n\r\n\r\n\r\n");
    CHECK(t.engine.historyLines() > 0);
    CHECK(markRow(t, 0, MarkEvent::PromptStart) == 0);
    CHECK(rowOfText(t, "PROMPT1$") == 0);
    CHECK(markRow(t, 1, MarkEvent::CommandDone) == 3);

    // Events keep arriving in ascending row order.
    int previous = -1;
    for (const CommandMark& mark : t.engine.commandMarks()) {
        CHECK(mark.row >= previous);
        previous = mark.row;
    }
}

void testCommandMarksResizeReflow() {
    Engine t;
    CHECK(t.init(30, 8));

    // Three rounds; the ~88-char outputs wrap into 3 rows at 30 columns.
    // Every round's prompt and output tag are unique, so search() pins the
    // text's absolute row and the marks must agree with it. Prompts carry no
    // trailing blank: history lines drop theirs.
    feedCommandRound(t, "P1>", "o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1"
                               "o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1o1TAG1", 7);
    t.feed("\r\n");
    feedCommandRound(t, "P2>", "o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2"
                               "o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2o2TAG2", 0);
    t.feed("\r\n");
    feedCommandRound(t, "P3>", "o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3"
                               "o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3o3TAG3", 1);
    t.feed("\r\n");

    // The anchor invariant holds before any resize.
    for (int round = 0; round < 3; ++round) {
        const std::string prompt = "P" + std::to_string(round + 1) + ">";
        const std::string tag = "TAG" + std::to_string(round + 1);
        const int promptRow = rowOfText(t, prompt);
        const int tagRow = rowOfText(t, tag);
        CHECK(promptRow >= 0);
        CHECK(tagRow >= 0);
        CHECK(markRow(t, round, MarkEvent::PromptStart) == promptRow);
        CHECK(markRow(t, round, MarkEvent::CommandStart) == promptRow);
        CHECK(markRow(t, round, MarkEvent::CommandDone) == tagRow + 1);
    }

    // Widening joins the wrapped outputs (3 rows -> 2 each): the grid content
    // shrinks, scrollback backfills, and the marks must follow their text.
    settleWrapBoundary(t);
    t.engine.resize(60, 8);
    for (int round = 0; round < 3; ++round) {
        const std::string prompt = "P" + std::to_string(round + 1) + ">";
        const std::string tag = "TAG" + std::to_string(round + 1);
        const int promptRow = rowOfText(t, prompt);
        const int tagRow = rowOfText(t, tag);
        CHECK(promptRow >= 0);
        CHECK(tagRow >= 0);
        CHECK(markRow(t, round, MarkEvent::PromptStart) == promptRow);
        CHECK(markRow(t, round, MarkEvent::CommandStart) == promptRow);
        CHECK(markRow(t, round, MarkEvent::CommandDone) == tagRow + 1);
    }

    // Narrow rows squeeze the live screen hard enough to spill rows into
    // scrollback. libvterm drops the breaking line's continuation rows on
    // this path, so the last output's tail (TAG3) can vanish from the buffer
    // entirely. The marks must stay inside the buffer and ascending either
    // way, and every text that survived must still carry its marks.
    settleWrapBoundary(t);
    t.engine.resize(30, 3);
    const std::span<const CommandMark> afterNarrow = t.engine.commandMarks();
    CHECK(!afterNarrow.empty());
    int previous = -1;
    for (const CommandMark& mark : afterNarrow) {
        CHECK(mark.row >= 0);
        CHECK(mark.row < t.engine.historyLines() + t.engine.rows());
        CHECK(mark.row >= previous);
        previous = mark.row;
    }
    for (int round = 0; round < 3; ++round) {
        const std::string prompt = "P" + std::to_string(round + 1) + ">";
        const std::string tag = "TAG" + std::to_string(round + 1);
        const int promptRow = rowOfText(t, prompt);
        if (promptRow >= 0) {
            CHECK(markRow(t, round, MarkEvent::PromptStart) == promptRow);
            CHECK(markRow(t, round, MarkEvent::CommandStart) == promptRow);
        }
        const int tagRow = rowOfText(t, tag);
        if (tagRow >= 0) {
            CHECK(markRow(t, round, MarkEvent::CommandDone) == tagRow + 1);
        }
    }
    // The last prompt survived the spill and keeps its mark.
    CHECK(rowOfText(t, "P3>") >= 0);
    CHECK(markRow(t, 2, MarkEvent::PromptStart) == rowOfText(t, "P3>"));
}

void testCommandMarksHistoryEviction() {
    // A 200-byte budget keeps a single short line (see testScrollbackByteLimit),
    // so every round evicts the previous rounds' lines and their marks.
    Engine t;
    CHECK(t.init(10, 3, 200));

    for (int round = 0; round < 6; ++round) {
        feedCommandRound(t, "c" + std::to_string(round) + ">",
                         "x" + std::to_string(round) + "x", round);
        t.feed("\r\n");

        // Marks stay ascending and inside the buffer.
        const std::span<const CommandMark> marks = t.engine.commandMarks();
        CHECK(!marks.empty());
        int previous = -1;
        for (const CommandMark& mark : marks) {
            CHECK(mark.row >= 0);
            CHECK(mark.row >= previous);
            previous = mark.row;
        }

        // A marks and their prompt text live and die together: every
        // searchable prompt has an A mark on its row, and every A mark sits
        // on a searchable prompt's row.
        std::vector<int> anchorRows;
        for (const CommandMark& mark : marks) {
            if (mark.event == MarkEvent::PromptStart) {
                anchorRows.push_back(mark.row);
            }
        }
        int searchable = 0;
        for (int earlier = 0; earlier <= round; ++earlier) {
            const std::string prompt = "c" + std::to_string(earlier) + ">";
            const int promptRow = rowOfText(t, prompt);
            if (promptRow < 0) continue;
            ++searchable;
            bool anchored = false;
            for (int row : anchorRows) anchored = anchored || row == promptRow;
            CHECK(anchored);
        }
        CHECK(anchorRows.size() == static_cast<size_t>(searchable));
    }

    // The oldest rounds must actually have been dropped, not merely shifted:
    // not every round can still have its A mark.
    const std::span<const CommandMark> marks = t.engine.commandMarks();
    size_t anchorCount = 0;
    for (const CommandMark& mark : marks) {
        if (mark.event == MarkEvent::PromptStart) ++anchorCount;
    }
    CHECK(anchorCount < 6);
    // The newest round's prompt is always the last A mark.
    const int newestPrompt = rowOfText(t, "c5>");
    CHECK(newestPrompt >= 0);
    CHECK(marks.back().event == MarkEvent::CommandDone);
    int lastAnchor = -1;
    for (const CommandMark& mark : marks) {
        if (mark.event == MarkEvent::PromptStart) lastAnchor = mark.row;
    }
    CHECK(lastAnchor == newestPrompt);

    // Dropping the whole scrollback budget keeps grid marks (re-anchored to
    // the live rows) and drops the rest.
    t.engine.setScrollbackLimit(0);
    CHECK(t.engine.historyLines() == 0);
    for (const CommandMark& mark : t.engine.commandMarks()) {
        CHECK(mark.row >= 0);
        CHECK(mark.row < t.engine.rows());
    }
}

void testCommandMarksAltScreen() {
    Engine t;
    CHECK(t.init(20, 4));
    feedCommandRound(t, "P>", "out", 5);
    const size_t primaryMarks = t.engine.commandMarks().size();
    CHECK(primaryMarks == 4);
    CHECK(markRow(t, 0, MarkEvent::PromptStart) == 0);

    // Marks recorded on the alternate screen anchor to the same absolute-row
    // space (history lines + alt-grid row); the alt grid never pushes
    // history, so nothing drifts while it produces output.
    t.feed("\x1b[?1049h");
    CHECK(t.engine.modes().altScreen);
    const int base = t.engine.historyLines();
    const int rowAtA = t.engine.cursor().y;
    t.feed("\x1b]133;A\x07vim\x1b]133;B\x07\x1b]133;C\x07");
    t.feed("\r\n\r\n\r\n");
    const int rowAtD = t.engine.cursor().y;
    t.feed(osc133D(9));
    CHECK(t.engine.historyLines() == base);
    CHECK(markRow(t, 1, MarkEvent::PromptStart) == base + rowAtA);
    CHECK(markRow(t, 1, MarkEvent::CommandDone) == base + rowAtD);
    CHECK(markExit(t, 1) == 9);

    // Resizing on the alt screen leaves the recorded anchors alone: the
    // primary reflow is not tracked while the alt grid owns the display.
    t.engine.resize(30, 4);
    CHECK(markRow(t, 1, MarkEvent::PromptStart) == base + rowAtA);
    CHECK(markRow(t, 0, MarkEvent::PromptStart) == 0);

    // Leaving the alt screen restores the primary buffer and its marks.
    t.feed("\x1b[?1049l");
    CHECK(!t.engine.modes().altScreen);
    CHECK(rowOfText(t, "P>") == 0);
    CHECK(markRow(t, 0, MarkEvent::PromptStart) == 0);
    CHECK(markRow(t, 0, MarkEvent::CommandDone) == 2);
    CHECK(t.engine.commandMarks().size() == primaryMarks + 4);
}

void testCommandMarksClearScrollback() {
    Engine t;
    CHECK(t.init(20, 2));
    feedCommandRound(t, "P>", "out", 3);
    CHECK(t.engine.historyLines() == 1);
    CHECK(markRow(t, 0, MarkEvent::PromptStart) == 0);
    CHECK(markRow(t, 0, MarkEvent::CommandDone) == 2);

    // CSI 3J erases the saved lines: history marks go with them, and the
    // grid mark (D) re-anchors onto the live rows.
    t.feed("\x1b[3J");
    CHECK(t.engine.historyLines() == 0);
    CHECK(markRow(t, 0, MarkEvent::PromptStart) == -1);
    checkSingleMark(t, MarkEvent::CommandDone, 1, 3);
}

// The public clearScrollback() must match the shell-driven CSI 3J path:
// history gone, viewport live, history marks dropped, grid marks re-anchored,
// and the damage generation advanced so the renderer repaints.
void testClearScrollbackMethod() {
    Engine t;
    CHECK(t.init(20, 2));
    feedCommandRound(t, "P>", "out", 3);
    CHECK(t.engine.historyLines() == 1);
    CHECK(markRow(t, 0, MarkEvent::PromptStart) == 0);
    CHECK(markRow(t, 0, MarkEvent::PromptEnd) == 0);
    CHECK(markRow(t, 0, MarkEvent::CommandStart) == 0);
    CHECK(markRow(t, 0, MarkEvent::CommandDone) == 2);

    t.engine.setScrollOffset(1);
    CHECK(t.engine.scrollOffset() == 1);
    t.engine.clearDamage();
    CHECK(!t.engine.anyDirty());
    const uint64_t generation = t.engine.damageGeneration();

    t.engine.clearScrollback();
    CHECK(t.engine.historyLines() == 0);
    CHECK(t.engine.scrollOffset() == 0);
    CHECK(t.engine.anyDirty());
    CHECK(t.engine.damageGeneration() > generation);
    // Marks in the evicted prefix die with their content; the grid mark
    // re-anchors onto the live row.
    CHECK(markRow(t, 0, MarkEvent::PromptStart) == -1);
    CHECK(markRow(t, 0, MarkEvent::PromptEnd) == -1);
    CHECK(markRow(t, 0, MarkEvent::CommandStart) == -1);
    checkSingleMark(t, MarkEvent::CommandDone, 1, 3);

    // Calling again with no history is safe and keeps the live mark.
    t.engine.clearScrollback();
    CHECK(t.engine.historyLines() == 0);
    CHECK(t.engine.scrollOffset() == 0);
    checkSingleMark(t, MarkEvent::CommandDone, 1, 3);
}

void testRailJumpKeepsTextAnchored() {
    // The click-jump the rail performs is setScrollOffset(history -
    // anchorRow): the prompt row lands at the viewport top. Regression for
    // the interaction contract: new output arriving mid-history must keep
    // the viewport text-anchored instead of yanking it back or drifting.
    Engine t;
    CHECK(t.init(20, 4));
    feedCommandRound(t, "P1>", "o1", 0);
    feedCommandRound(t, "P2>", "o2", 5);
    feedCommandRound(t, "P3>", "o3", 0);
    for (int i = 0; i < 4; ++i) t.feed("\r\n");
    CHECK(t.engine.historyLines() > 0);

    const int anchor = markRow(t, 1, MarkEvent::PromptStart);
    CHECK(anchor == rowOfText(t, "P2>"));
    const int history = t.engine.historyLines();

    // The jump: clamp(history - anchor, 0, history) aligns the prompt with
    // the viewport top. Mid-history here (P2 is not the newest round).
    t.engine.setScrollOffset(history - anchor);
    CHECK(t.engine.scrollOffset() == history - anchor);
    CHECK(t.engine.scrollOffset() > 0);
    CHECK_EQ_STR(t.row(0), "P2>");
    CHECK(markRow(t, 1, MarkEvent::PromptStart) == anchor);

    // Output while mid-history: every pushed line shifts the offset with the
    // text, so the jumped-to prompt stays at the top and the mark keeps its
    // absolute row.
    const int before = t.engine.scrollOffset();
    const int historyBefore = t.engine.historyLines();
    t.feed("\r\nmore\r\noutput\r\n");
    CHECK(t.engine.historyLines() == historyBefore + 3);
    CHECK(t.engine.scrollOffset() == before + 3);
    CHECK_EQ_STR(t.row(0), "P2>");
    CHECK(markRow(t, 1, MarkEvent::PromptStart) == anchor);

    // The mark still points at its prompt: the rail's next jump lands on the
    // same text.
    CHECK(markRow(t, 1, MarkEvent::PromptStart) == rowOfText(t, "P2>"));
}

void testCommandMarksMalformed() {
    Engine t;
    CHECK(t.init(20, 4));

    // Unknown final letter, unknown command, an OSC with no command number,
    // and a bare 133 with an empty payload produce nothing.
    t.feed("\x1b]133;E\x07");
    t.feed("\x1b]533;A\x07");
    t.feed("\x1b];A\x07");
    t.feed("\x1b]133\x07");
    t.feed("\x1b]133;\x07");
    CHECK(t.engine.commandMarks().empty());

    // A truncated D (no terminator) must not leak into the next sequence:
    // aborting the string with CAN discards the pending payload, and the
    // following A is the only mark.
    t.feed("\x1b]133;D;12");
    t.feed("junk that never closes the OSC");
    t.feed("\x18");
    t.feed("\x1b]133;A\x07prompt\x07");
    CHECK(t.engine.commandMarks().size() == 1);
    CHECK(markRow(t, 0, MarkEvent::PromptStart) == 0);

    // A truncated payload followed by a fresh 133 sequence records nothing
    // at all: libvterm swallows the introducer while a string is still open.
    // No crash, no fabricated mark.
    t.feed("\x1b]133;D;99");
    t.feed("more unclosed junk");
    t.feed("\x1b]133;A\x07");
    CHECK(t.engine.commandMarks().size() == 1);

    // Garbage exit codes: non-digit fields and negatives are rejected; extra
    // parameters after the code are ignored; a huge digit run saturates
    // instead of overflowing.
    t.feed("\x1b]133;D;abc\x07");
    t.feed("\x1b]133;D;-1\x07");
    t.feed("\x1b]133;D;12;34\x07");
    CHECK(markCount(t, MarkEvent::CommandDone) == 1);
    CHECK(markExit(t, 0) == 12);
    std::string huge = "\x1b]133;D;";
    huge.append(64, '9');
    huge.push_back('\x07');
    t.feed(huge);
    CHECK(markCount(t, MarkEvent::CommandDone) == 2);
    CHECK(markExit(t, 1) == std::numeric_limits<int>::max());

    // A/B/C tolerate integration parameters (FinalTerm's cl=m style).
    t.feed("\x1b]133;A;cl=m\x07");
    CHECK(markCount(t, MarkEvent::PromptStart) == 2);

    // A very long non-133 payload must not grow memory without bound or
    // leak into the 133 parser.
    std::string longTitle = "\x1b]2;";
    longTitle.append(8192, 't');
    longTitle.push_back('\x07');
    t.feed(longTitle);
    CHECK(t.engine.title().size() == 8192);
    CHECK(t.engine.commandMarks().size() == 4);
}

// ---------------------------------------------------------------------------
// Hover tooltip: the typed command text extracted at the B..C boundaries.
// ---------------------------------------------------------------------------

void testCommandInputTextDoubleEmitter() {
    // Regression from a real shell running two emitter hooks side by side:
    // our A is followed by the other hook's D for the *previous* command and
    // its own duplicate A before the round's B. The extraction must tolerate
    // both and still read the typed input of this round.
    Engine t;
    CHECK(t.init(20, 4));

    t.feed("\x1b]133;A\x07");              // our A (precmd, before the prompt)
    t.feed("\x1b]133;D;0\x07");            // foreign D for the previous command
    t.feed("\x1b]133;A\x07");              // foreign duplicate A
    t.feed("in@host:~$ ");                  // the prompt text
    t.feed("\x1b]133;B\x07");              // the round's B
    CHECK(markCol(t, 0, MarkEvent::PromptEnd) == 11);
    t.feed("echo hi\r\n");
    t.feed("\x1b]133;C\x07");
    t.feed("\x1b]133;C\x07");              // foreign duplicate C
    t.feed("out\r\n");
    t.feed(osc133D(7));

    const int anchor = markRow(t, 0, MarkEvent::PromptStart);
    CHECK_EQ_STR(t.engine.commandInputText(anchor), "echo hi");
}

void testCommandInputTextSingleLine() {
    Engine t;
    CHECK(t.init(20, 4));

    // The prompt is decoration: B records the cursor column right after it,
    // so extraction starts there and never sees the prompt text.
    t.feed("\x1b]133;A\x07in@host:~$ ");
    t.feed("\x1b]133;B\x07");
    CHECK(markRow(t, 0, MarkEvent::PromptEnd) == 0);
    CHECK(markCol(t, 0, MarkEvent::PromptEnd) == 11);
    // The echoed input, then the Enter the user pressed (C lands after the
    // echo at column 0 of the next row, the order real shells emit).
    t.feed("echo hi\r\n");
    t.feed("\x1b]133;C\x07");
    CHECK(markCol(t, 0, MarkEvent::CommandStart) == 0);
    t.feed("out\r\n");
    t.feed(osc133D(0));

    const int anchor = markRow(t, 0, MarkEvent::PromptStart);
    CHECK_EQ_STR(t.engine.commandInputText(anchor), "echo hi");

    // The rows scrolled into history keep extracting: the accessor reads
    // absolute rows, not the viewport.
    t.feed("\r\n\r\n\r\n\r\n");
    CHECK(t.engine.historyLines() > 0);
    CHECK_EQ_STR(t.engine.commandInputText(anchor), "echo hi");

    // Some integrations emit C before the echoed Enter: the recorded cursor
    // column then ends the input on the B row itself.
    t.feed("\x1b]133;A\x07$ ");
    t.feed("\x1b]133;B\x07ls -l");
    t.feed("\x1b]133;C\x07\r\n");
    t.feed(osc133D(0));
    CHECK_EQ_STR(t.engine.commandInputText(markRow(t, 1, MarkEvent::PromptStart)),
                 "ls -l");
}

void testCommandInputTextEmptyInput() {
    Engine t;
    CHECK(t.init(20, 4));

    // Enter on an empty prompt: the echoed newline moves the cursor, C
    // arrives at column 0 one row below B, and the B row holds nothing past
    // the prompt column.
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07\r\n\x1b]133;C\x07");
    t.feed(osc133D(0));
    CHECK_EQ_STR(t.engine.commandInputText(markRow(t, 0, MarkEvent::PromptStart)),
                 "");

    // B and C back to back (C recorded before any echo) are equally empty.
    t.feed("\r\n\x1b]133;A\x07$ \x1b]133;B\x07\x1b]133;C\x07");
    t.feed(osc133D(0));
    CHECK_EQ_STR(t.engine.commandInputText(markRow(t, 1, MarkEvent::PromptStart)),
                 "");
}

void testCommandInputTextWrapsAndJoins() {
    Engine t;
    CHECK(t.init(10, 6));

    // A long input soft-wraps; the echoed Enter lands on the row after the
    // last wrapped row. The wrapped rows glue back into the original text.
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07");
    t.feed("echo aaaaaaaaaaaaaaaaaaaa");  // 24 chars wrap over 3 rows
    t.feed("\r\n\x1b]133;C\x07");
    t.feed(osc133D(0));
    CHECK_EQ_STR(t.engine.commandInputText(0),
                 "echo aaaaaaaaaaaaaaaaaaaa");

    // Rows the input broke explicitly (a pasted multiline command) keep
    // their real newlines instead of gluing.
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07" "echo a\r\necho b");
    t.feed("\r\n\x1b]133;C\x07");
    t.feed(osc133D(0));
    CHECK_EQ_STR(t.engine.commandInputText(markRow(t, 1, MarkEvent::PromptStart)),
                 "echo a\necho b");
}

void testCommandInputTextWideAndCombining() {
    Engine t;
    CHECK(t.init(20, 4));

    // Wide cells reconstruct from their left halves (the right halves carry
    // no codepoint) and a combining mark rides on its base.
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07");
    t.feed("\xE4\xBD\xA0\xE5\xA5\xBD e\xCC\x81");  // 你好 + decomposed é
    t.feed("\r\n\x1b]133;C\x07");
    t.feed(osc133D(0));
    CHECK_EQ_STR(t.engine.commandInputText(0),
                 "\xE4\xBD\xA0\xE5\xA5\xBD e\xCC\x81");
}

void testCommandInputTextDegenerate() {
    Engine t;
    CHECK(t.init(20, 4));

    // No C at all (a partial integration): the B row alone is the fallback.
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07" "echo");
    t.feed(osc133D(0));
    CHECK_EQ_STR(t.engine.commandInputText(0), "echo");

    // Trailing blanks the user left on the line never reach the tooltip.
    t.feed("\r\n\x1b]133;A\x07$ \x1b]133;B\x07ls   \x1b]133;C\x07");
    t.feed(osc133D(0));
    CHECK_EQ_STR(t.engine.commandInputText(markRow(t, 1, MarkEvent::PromptStart)),
                 "ls");

    // An anchor with no matching mark, and a bogus one, extract nothing.
    CHECK(t.engine.commandInputText(999).empty());
    CHECK(t.engine.commandInputText(-1).empty());
    // A stream without any marks extracts nothing.
    Engine bare;
    CHECK(bare.init(20, 4));
    bare.feed("plain output\r\n");
    CHECK(bare.engine.commandInputText(0).empty());
}

void testCommandOutputTextTail() {
    Engine t;
    CHECK(t.init(20, 6));
    // The prompt echo, then C at column 0 on the row after the Enter; D
    // closes the output.
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07");
    t.feed("echo one\r\n\x1b]133;C\x07");
    t.feed("alpha\r\nbeta\r\n");
    t.feed(osc133D(0));
    CHECK_EQ_STR(t.engine.commandOutputText(0), "alpha\nbeta");

    // The output rows keep extracting after they scroll into history.
    t.feed("\r\n\r\n\r\n\r\n");
    CHECK(t.engine.historyLines() > 0);
    CHECK_EQ_STR(t.engine.commandOutputText(0), "alpha\nbeta");

    // A command still running has no D yet: the live grid's tail is the
    // output.
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07");
    t.feed("sleep 1\r\n\x1b]133;C\x07");
    t.feed("running output\r\n");
    CHECK_EQ_STR(t.engine.commandOutputText(
                     markRow(t, 1, MarkEvent::PromptStart)),
                 "running output");

    // Output without a trailing newline: D lands on the output row at the
    // cursor column, and the text up to that column is the output.
    t.feed("\x1b]133;D;0\x07");
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07");
    t.feed("printf foo\r\n\x1b]133;C\x07");
    t.feed("foo");
    t.feed(osc133D(0));
    CHECK_EQ_STR(t.engine.commandOutputText(
                     markRow(t, 2, MarkEvent::PromptStart)),
                 "foo");
}

void testCommandOutputTextWraps() {
    Engine t;
    CHECK(t.init(10, 8));
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07");
    t.feed("run\r\n\x1b]133;C\x07");
    // 16 cells over a 10-cell grid: two soft-wrapped rows glue back into one
    // logical line.
    t.feed("0123456789abcdef");
    t.feed("\r\n");
    t.feed(osc133D(0));
    CHECK_EQ_STR(t.engine.commandOutputText(0), "0123456789abcdef");
}

void testCommandOutputTextKeepsTailWindow() {
    Engine t;
    CHECK(t.init(20, 6));
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07");
    t.feed("long\r\n\x1b]133;C\x07");
    for (int i = 0; i < 100; ++i) {
        t.feed("line " + std::to_string(i) + "\r\n");
    }
    t.feed(osc133D(0));
    const std::string out = t.engine.commandOutputText(0);
    // The scan is bounded to the tail: the newest lines survive, the oldest
    // are outside the window.
    CHECK(out.find("line 99") != std::string::npos);
    CHECK(out.find("line 0\n") == std::string::npos);
}

void testCommandOutputTextStopsAtNextPrompt() {
    Engine t;
    CHECK(t.init(20, 6));
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07");
    t.feed("cmd\r\n\x1b]133;C\x07");
    t.feed("orphan output\r\n");
    // The command's D was lost: the next prompt bounds its output instead of
    // letting the preview run into the following round.
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07");
    t.feed(osc133D(0));
    CHECK_EQ_STR(t.engine.commandOutputText(0), "orphan output");
}

void testCommandOutputTextDoubleEmitter() {
    Engine t;
    CHECK(t.init(20, 6));
    t.feed("\x1b]133;A\x07");
    t.feed("\x1b]133;D;9\x07");  // foreign D for the previous command
    t.feed("\x1b]133;A\x07");    // foreign duplicate A
    t.feed("$ \x1b]133;B\x07");
    t.feed("echo hi\r\n\x1b]133;C\x07");
    t.feed("\x1b]133;C\x07");  // foreign duplicate C
    t.feed("hi\r\n");
    t.feed(osc133D(7));
    CHECK_EQ_STR(t.engine.commandOutputText(
                     markRow(t, 0, MarkEvent::PromptStart)),
                 "hi");
}

void testCommandOutputTextDegenerate() {
    Engine t;
    CHECK(t.init(20, 4));
    // No C at all (a partial integration): the output start is unknown.
    t.feed("\x1b]133;A\x07$ \x1b]133;B\x07");
    t.feed(osc133D(0));
    CHECK(t.engine.commandOutputText(0).empty());
    CHECK(t.engine.commandOutputText(999).empty());
    CHECK(t.engine.commandOutputText(-1).empty());
    // A stream without any marks extracts nothing.
    Engine bare;
    CHECK(bare.init(20, 4));
    bare.feed("plain output\r\n");
    CHECK(bare.engine.commandOutputText(0).empty());
}

// ---------------------------------------------------------------------------
// OSC 52 clipboard
// ---------------------------------------------------------------------------

constexpr size_t kOsc52Limit = 1024u * 1024u;

// libvterm decodes base64 itself, so the tests only need an encoder.
std::string base64Encode(std::string_view input) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((input.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= input.size()) {
        const uint32_t v = (static_cast<uint8_t>(input[i]) << 16) |
                           (static_cast<uint8_t>(input[i + 1]) << 8) |
                           static_cast<uint8_t>(input[i + 2]);
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back(kAlphabet[(v >> 6) & 0x3F]);
        out.push_back(kAlphabet[v & 0x3F]);
        i += 3;
    }
    const size_t rest = input.size() - i;
    if (rest == 1) {
        const uint32_t v = static_cast<uint8_t>(input[i]) << 16;
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out += "==";
    } else if (rest == 2) {
        const uint32_t v = (static_cast<uint8_t>(input[i]) << 16) |
                           (static_cast<uint8_t>(input[i + 1]) << 8);
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back(kAlphabet[(v >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

std::string osc52Set(std::string_view targets, std::string_view payload) {
    std::string seq = "\x1b]52;";
    seq += targets;
    seq.push_back(';');
    seq += base64Encode(payload);
    seq += "\x1b\\";
    return seq;
}

std::string osc52Query(std::string_view targets) {
    std::string seq = "\x1b]52;";
    seq += targets;
    seq += ";?\x1b\\";
    return seq;
}

struct ClipboardRecorder {
    int writes = 0;
    int reads = 0;
    VTermEngine::ClipboardTarget target =
        VTermEngine::ClipboardTarget::Clipboard;
    VTermEngine::ClipboardTarget readTarget =
        VTermEngine::ClipboardTarget::Clipboard;
    std::string text;
    std::string readText;
};

// OSC 7 working directory ----------------------------------------------------

// One complete OSC 7 report, ST-terminated.
std::string osc7(std::string_view payload) {
    return "\x1b]7;" + std::string(payload) + "\x1b\\";
}

void testOsc7FileUrl() {
    Engine t;
    CHECK(t.init(20, 4));
    CHECK(t.engine.workingDirectory().empty());

    t.feed(osc7("file://localhost/Users/kali/projects"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/Users/kali/projects");

    // The host names the machine the shell runs on, not the tab's: it is
    // ignored, so a remote shell's report still names a local path.
    t.feed(osc7("file://build-host/srv/app"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/srv/app");

    // An empty authority is the same form.
    t.feed(osc7("file:///tmp"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/tmp");

    // BEL terminates an OSC string as well as ST.
    t.feed("\x1b]7;file://host/var/log\x07");
    CHECK_EQ_STR(t.engine.workingDirectory(), "/var/log");

    // The scheme is ASCII case-insensitive (RFC 3986).
    t.feed(osc7("FILE://host/opt"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/opt");

    // The root directory is a valid report.
    t.feed(osc7("file://host/"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/");
}

void testOsc7Fragmented() {
    Engine t;
    CHECK(t.init(20, 4));

    // Split inside the OSC introducer, inside the payload and inside ST.
    t.feed("\x1b");
    t.feed("]7;file://local");
    t.feed("host/a/b c");
    t.feed("\x1b");
    t.feed("\\");
    CHECK_EQ_STR(t.engine.workingDirectory(), "/a/b c");

    // Split immediately after "7;" (empty initial payload) and again with the
    // tail and the BEL terminator arriving in one later fragment.
    t.feed("\x1b]7;");
    t.feed("file://h/second\x07");
    CHECK_EQ_STR(t.engine.workingDirectory(), "/second");

    t.feed("\x1b]7;file://h/thi");
    t.feed("rd\x07");
    CHECK_EQ_STR(t.engine.workingDirectory(), "/third");
}

void testOsc7PercentDecoding() {
    Engine t;
    CHECK(t.init(20, 4));

    t.feed(osc7("file://host/Users/a%20b"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/Users/a b");

    // %2F decodes to a separator, %25 to a literal percent.
    t.feed(osc7("file://host/a%2Fb%25c"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/a/b%c");

    // UTF-8 bytes pass through the decode unchanged.
    t.feed(osc7("file://host/%E4%B8%AD%E6%96%87"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/\xE4\xB8\xAD\xE6\x96\x87");
}

void testOsc7RejectsMalformed() {
    Engine t;
    CHECK(t.init(20, 4));
    t.feed(osc7("file://host/keep"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");

    // Only the file scheme is accepted.
    t.feed(osc7("http://host/elsewhere"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");
    t.feed(osc7("mailto:someone@example.com"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");

    // No absolute path after the authority; the single-slash and bare forms
    // are outside the shell-integration shape and are not guessed at.
    t.feed(osc7("file://host"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");
    t.feed(osc7("file://hostrelative"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");
    t.feed(osc7("file:/tmp"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");
    t.feed(osc7("file:tmp"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");

    // Empty and truncated payloads.
    t.feed(osc7(""));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");
    t.feed(osc7("file:"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");

    // Broken percent encodings: a stray '%', a truncated pair, a non-hex pair.
    t.feed(osc7("file://host/bad%"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");
    t.feed(osc7("file://host/bad%4"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");
    t.feed(osc7("file://host/bad%zz"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");

    // Control bytes in the decoded path. The raw ones never reach the payload
    // (libvterm splits a string at NUL/DEL and treats other C0 as terminal
    // controls), so the encoded forms are what a hook can actually send.
    t.feed(osc7("file://host/bad%0Apath"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");
    t.feed(osc7("file://host/bad%00path"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");
    t.feed(osc7("file://host/bad%7Fpath"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");
    t.feed(osc7("file://host/bad%1Bpath"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");

    // A valid report still lands after the rejected ones.
    t.feed(osc7("file://host/after"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/after");
}

void testOsc7LengthLimits() {
    Engine t;
    CHECK(t.init(20, 4));
    t.feed(osc7("file://host/keep"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/keep");

    // 4096 decoded bytes fit: "/" plus 4095 'a'.
    const std::string fits = "/" + std::string(4095, 'a');
    t.feed(osc7("file://host" + fits));
    CHECK(t.engine.workingDirectory() == fits);

    // 4097 decoded bytes are rejected and the stored path survives.
    const std::string tooLong = "/" + std::string(4096, 'a');
    t.feed(osc7("file://host" + tooLong));
    CHECK(t.engine.workingDirectory() == fits);

    // A payload that outgrows even the encoded-path accumulation cap is
    // discarded without touching the stored path.
    t.feed("\x1b]7;file://host/" + std::string(20000, 'a'));
    t.feed("\x07");
    CHECK(t.engine.workingDirectory() == fits);

    // ... and the next valid report is parsed normally.
    t.feed(osc7("file://host/recovered"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/recovered");
}

void testOsc7AltScreenAndReinit() {
    Engine t;
    CHECK(t.init(20, 4));
    t.feed(osc7("file://host/before"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/before");

    // The alternate screen keeps the state: a full-screen program must not
    // erase where the shell lives, and its own report still counts.
    t.feed("\x1b[?1049h");
    CHECK_EQ_STR(t.engine.workingDirectory(), "/before");
    t.feed(osc7("file://host/inside"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/inside");
    t.feed("\x1b[?1049l");
    CHECK_EQ_STR(t.engine.workingDirectory(), "/inside");

    // init() and shutdown() clear it: a rebuilt engine has no history.
    CHECK(t.init(20, 4));
    CHECK(t.engine.workingDirectory().empty());
    t.feed(osc7("file://host/again"));
    CHECK_EQ_STR(t.engine.workingDirectory(), "/again");
    t.engine.shutdown();
    CHECK(t.engine.workingDirectory().empty());
}

std::string osc9(std::string_view message) {
    return "\x1b]9;" + std::string(message) + "\x1b\\";
}

std::string osc777Notify(std::string_view title, std::string_view body) {
    return "\x1b]777;notify;" + std::string(title) + ";" + std::string(body) +
           "\x1b\\";
}

void checkNotification(Engine& t,
                       std::string_view expectedTitle,
                       std::string_view expectedBody) {
    const std::optional<VTermEngine::Notification> note =
        t.engine.takeNotification();
    if (!note) {
        std::fprintf(stderr, "expected a notification\n");
        ++gFailures;
        return;
    }
    CHECK_EQ_STR(note->title, std::string(expectedTitle));
    CHECK_EQ_STR(note->body, std::string(expectedBody));
}

void testOsc9Notification() {
    Engine t;
    CHECK(t.init(40, 4));

    // The payload does not print: the sequence is consumed, not echoed.
    t.feed("before");
    t.feed(osc9("build finished"));
    t.feed(" after");
    CHECK_EQ_STR(t.row(0), "before after");
    checkNotification(t, "", "build finished");
    CHECK(!t.engine.takeNotification());

    // BEL terminates the string as well as ST.
    t.feed("\x1b]9;done\x07");
    checkNotification(t, "", "done");

    // Only the command's first semicolon is a separator; the rest belongs to
    // the message.
    t.feed(osc9("one;two;three"));
    checkNotification(t, "", "one;two;three");

    // UTF-8 passes through unchanged.
    t.feed(osc9("\xE4\xB8\xAD\xE6\x96\x87 ok"));
    checkNotification(t, "", "\xE4\xB8\xAD\xE6\x96\x87 ok");
}

void testOsc777Notification() {
    Engine t;
    CHECK(t.init(40, 4));
    CHECK(!t.engine.takeNotification());

    t.feed(osc777Notify("Build", "finished"));
    checkNotification(t, "Build", "finished");

    // The body keeps every semicolon after the second separator.
    t.feed(osc777Notify("Deploy", "prod; eu-west; now"));
    checkNotification(t, "Deploy", "prod; eu-west; now");

    // An empty field is allowed as long as the structure is there: some
    // programs send a title-only alert.
    t.feed(osc777Notify("Title only", ""));
    checkNotification(t, "Title only", "");
    t.feed(osc777Notify("", "body only"));
    checkNotification(t, "", "body only");
    t.feed("\x1b]777;notify;bel;terminated\x07");
    checkNotification(t, "bel", "terminated");
}

void testNotificationFragments() {
    Engine t;
    CHECK(t.init(40, 4));

    // Split inside the introducer, the command, the payload and inside ST.
    t.feed("\x1b");
    t.feed("]9;half");
    CHECK(!t.engine.takeNotification());  // not final yet
    t.feed(" a message");
    CHECK(!t.engine.takeNotification());
    t.feed("\x1b");
    t.feed("\\");
    checkNotification(t, "", "half a message");

    // The 777 subcommand and both separators may arrive in different
    // fragments.
    t.feed("\x1b]77");
    t.feed("7;not");
    t.feed("ify;Split");
    t.feed(" title;Split");
    t.feed(" body\x07");
    checkNotification(t, "Split title", "Split body");
}

void testNotificationTruncation() {
    Engine t;
    CHECK(t.init(40, 4));

    // 4096 bytes fit exactly; the next byte is truncated away.
    const std::string limit(4096, 'a');
    t.feed(osc9(limit));
    checkNotification(t, "", limit);
    t.feed(osc9(limit + "rest"));
    checkNotification(t, "", limit);

    // The title has its own cap, independent of the body.
    const std::string longTitle(5000, 't');
    t.feed(osc777Notify(longTitle, "body"));
    checkNotification(t, std::string(4096, 't'), "body");

    // A cut that would split a UTF-8 codepoint backs off to the boundary:
    // 4095 'a' plus a 3-byte character cannot keep the partial character.
    const std::string boundary = std::string(4095, 'a') + "\xE4\xB8\xAD";
    t.feed(osc9(boundary));
    checkNotification(t, "", std::string(4095, 'a'));

    // A body over the cap is truncated, not dropped.
    t.feed(osc777Notify("t", std::string(6000, 'b')));
    checkNotification(t, "t", std::string(4096, 'b'));
}

void testNotificationQueueLimit() {
    Engine t;
    CHECK(t.init(40, 4));

    for (int i = 0; i < 20; ++i) {
        t.feed(osc777Notify("n" + std::to_string(i), "b" + std::to_string(i)));
    }
    // The queue holds the newest 16, oldest dropped: n4 .. n19.
    const std::vector<VTermEngine::Notification> notes =
        t.engine.drainNotifications();
    CHECK(notes.size() == 16);
    if (notes.size() == 16) {
        CHECK_EQ_STR(notes.front().title, "n4");
        CHECK_EQ_STR(notes.back().title, "n19");
        for (size_t i = 0; i < notes.size(); ++i) {
            CHECK_EQ_STR(notes[i].title, "n" + std::to_string(i + 4));
        }
    }
    CHECK(t.engine.drainNotifications().empty());
}

void testNotificationInvalidPayload() {
    Engine t;
    CHECK(t.init(40, 4));

    // Empty message, unknown 777 subcommand, missing separators, empty
    // subcommand: none of these produce a notification.
    t.feed("\x1b]9;\x07");
    t.feed("\x1b]9\x07");
    t.feed("\x1b]777;notify\x07");
    t.feed("\x1b]777;notify;title\x07");
    t.feed("\x1b]777;notify;;\x07");
    t.feed("\x1b]777;foo;title;body\x07");
    t.feed("\x1b]777;;title;body\x07");
    t.feed("\x1b]777;\x07");
    t.feed("\x1b]9;still\x07");
    checkNotification(t, "", "still");

    // A 777 payload interrupted by CAN is discarded and the next sequence
    // parses from a clean state.
    t.feed("\x1b]777;notify;cut\x18\x07");
    CHECK(!t.engine.takeNotification());
    t.feed(osc777Notify("after", "reset"));
    checkNotification(t, "after", "reset");

    // An oversized subcommand is unknown, not a match.
    t.feed("\x1b]777;" + std::string(40, 'x') + ";t;b\x07");
    CHECK(!t.engine.takeNotification());
}

void testNotificationDrain() {
    Engine t;
    CHECK(t.init(40, 4));

    // takeNotification pops in order, oldest first.
    t.feed(osc9("first"));
    t.feed(osc9("second"));
    checkNotification(t, "", "first");
    checkNotification(t, "", "second");
    CHECK(!t.engine.takeNotification());

    // drainNotifications returns everything in order and empties the queue.
    t.feed(osc9("a"));
    t.feed(osc9("b"));
    t.feed(osc9("c"));
    const std::vector<VTermEngine::Notification> notes =
        t.engine.drainNotifications();
    CHECK(notes.size() == 3);
    if (notes.size() == 3) {
        CHECK_EQ_STR(notes[0].body, "a");
        CHECK_EQ_STR(notes[1].body, "b");
        CHECK_EQ_STR(notes[2].body, "c");
    }
    CHECK(t.engine.drainNotifications().empty());
    CHECK(!t.engine.takeNotification());

    // Draining a notification does not disturb the terminal: the title set
    // through OSC 0 and the screen text stay as they were.
    t.feed("kept");
    t.feed("\x1b]0;window title\x07");
    t.feed(osc9("note"));
    CHECK_EQ_STR(t.engine.title(), "window title");
    CHECK_EQ_STR(t.row(0), "kept");
    t.engine.drainNotifications();
    CHECK_EQ_STR(t.engine.title(), "window title");
    CHECK_EQ_STR(t.row(0), "kept");

    // shutdown() drops anything left, so a rebuilt engine starts clean.
    t.feed(osc9("stale"));
    t.engine.shutdown();
    CHECK(!t.engine.takeNotification());
}

void attachClipboard(Engine& t, ClipboardRecorder* rec) {
    t.engine.setClipboardHooks(
        [rec](VTermEngine::ClipboardTarget target, std::string_view text) {
            ++rec->writes;
            rec->target = target;
            rec->text.assign(text);
        },
        [rec](VTermEngine::ClipboardTarget target) {
            ++rec->reads;
            rec->readTarget = target;
            return rec->readText;
        });
}

void testOsc52WritesDecodedText() {
    Engine t;
    CHECK(t.init(20, 4));
    ClipboardRecorder rec;
    attachClipboard(t, &rec);

    t.feed(osc52Set("c", "hello"));
    CHECK(rec.writes == 1);
    CHECK(rec.target == VTermEngine::ClipboardTarget::Clipboard);
    CHECK_EQ_STR(rec.text, "hello");
    CHECK_EQ_STR(t.output, "");  // a set never produces output

    // BEL is accepted as the OSC terminator too.
    t.feed("\x1b]52;c;aGVsbG8=\x07");
    CHECK(rec.writes == 2);
    CHECK_EQ_STR(rec.text, "hello");

    // An empty payload clears the clipboard instead of being ignored.
    t.feed(osc52Set("c", ""));
    CHECK(rec.writes == 3);
    CHECK_EQ_STR(rec.text, "");
}

void testOsc52FragmentedWrite() {
    Engine t;
    CHECK(t.init(20, 4));
    ClipboardRecorder rec;
    attachClipboard(t, &rec);

    // Split inside the base64 body and again inside the ST terminator.
    t.feed("\x1b]52;c;aGVs");
    t.feed("bG8=");
    t.feed("\x1b");
    t.feed("\\");
    CHECK(rec.writes == 1);
    CHECK_EQ_STR(rec.text, "hello");

    // Split inside the OSC command itself.
    rec.text.clear();
    t.feed("\x1b]52;");
    t.feed("p;aGVsbG8=\x1b\\");
    CHECK(rec.writes == 2);
    CHECK_EQ_STR(rec.text, "hello");
    CHECK(rec.target == VTermEngine::ClipboardTarget::Primary);
}

void testOsc52Targets() {
    Engine t;
    CHECK(t.init(20, 4));
    ClipboardRecorder rec;
    attachClipboard(t, &rec);

    t.feed(osc52Set("p", "one"));
    CHECK(rec.target == VTermEngine::ClipboardTarget::Primary);
    t.feed(osc52Set("q", "two"));
    CHECK(rec.target == VTermEngine::ClipboardTarget::Primary);
    // Any combination of target bits serves the clipboard only.
    t.feed(osc52Set("c;p", "three"));
    CHECK(rec.target == VTermEngine::ClipboardTarget::Clipboard);
    t.feed(osc52Set("pq", "four"));
    CHECK(rec.target == VTermEngine::ClipboardTarget::Clipboard);
}

void testOsc52Modes() {
    Engine t;
    CHECK(t.init(20, 4));
    ClipboardRecorder rec;
    rec.readText = "clip";
    attachClipboard(t, &rec);

    // Default write: writes are delivered, queries answer with an empty
    // payload and never touch the read hook.
    t.feed(osc52Set("c", "first"));
    CHECK(rec.writes == 1);
    t.output.clear();
    t.feed(osc52Query("c"));
    CHECK_EQ_STR(t.output, "\x1b]52;c;\x1b\\");
    CHECK(rec.reads == 0);

    // off: writes are rejected, queries still answer empty.
    t.engine.setOsc52Mode(Osc52Mode::Off);
    t.feed(osc52Set("c", "second"));
    CHECK(rec.writes == 1);
    t.output.clear();
    t.feed(osc52Query("c"));
    CHECK_EQ_STR(t.output, "\x1b]52;c;\x1b\\");
    CHECK(rec.reads == 0);

    // read-write: queries return the current clipboard text, encoded by
    // libvterm with the requested target letter.
    t.engine.setOsc52Mode(Osc52Mode::ReadWrite);
    t.feed(osc52Set("c", "third"));
    CHECK(rec.writes == 2);
    t.output.clear();
    t.feed(osc52Query("c"));
    CHECK_EQ_STR(t.output, "\x1b]52;c;" + base64Encode("clip") + "\x1b\\");
    CHECK(rec.reads == 1);
    CHECK(rec.readTarget == VTermEngine::ClipboardTarget::Clipboard);

    t.output.clear();
    t.feed(osc52Query("p"));
    CHECK_EQ_STR(t.output, "\x1b]52;p;" + base64Encode("clip") + "\x1b\\");
    CHECK(rec.readTarget == VTermEngine::ClipboardTarget::Primary);

    // An empty read result still gets a well-formed reply.
    rec.readText.clear();
    t.output.clear();
    t.feed(osc52Query("c"));
    CHECK_EQ_STR(t.output, "\x1b]52;c;\x1b\\");

    // A query without hooks must not wait for a timeout either.
    Engine bare;
    CHECK(bare.init(20, 4));
    bare.engine.setOsc52Mode(Osc52Mode::ReadWrite);
    bare.feed(osc52Query("c"));
    CHECK_EQ_STR(bare.output, "\x1b]52;c;\x1b\\");
}

void testOsc52SizeLimit() {
    Engine t;
    CHECK(t.init(20, 4));
    ClipboardRecorder rec;
    attachClipboard(t, &rec);

    // Exactly 1 MiB is allowed.
    const std::string atLimit(kOsc52Limit, 'a');
    t.feed(osc52Set("c", atLimit));
    CHECK(rec.writes == 1);
    CHECK(rec.text.size() == kOsc52Limit);

    // One byte over is dropped whole.
    rec.writes = 0;
    rec.text.clear();
    const std::string overLimit(kOsc52Limit + 1, 'b');
    t.feed(osc52Set("c", overLimit));
    CHECK(rec.writes == 0);
    CHECK(rec.text.empty());

    // A fragmented transfer that crosses the cap at the end is still dropped:
    // no partial clipboard write reaches the hook.
    rec.writes = 0;
    const std::string half = base64Encode(std::string_view(overLimit).substr(
        0, kOsc52Limit / 2));
    const std::string rest = base64Encode(std::string_view(overLimit).substr(
        kOsc52Limit / 2));
    t.feed("\x1b]52;c;");
    t.feed(half);
    t.feed(rest);
    t.feed("\x1b\\");
    CHECK(rec.writes == 0);

    // A read result over the cap is answered with an empty payload.
    t.engine.setOsc52Mode(Osc52Mode::ReadWrite);
    rec.readText = overLimit;
    t.output.clear();
    t.feed(osc52Query("c"));
    CHECK_EQ_STR(t.output, "\x1b]52;c;\x1b\\");
}

// The hooks belong to the application object, so shutdown() must drop them;
// a fresh init() parses OSC 52 again but never calls the old recorder.
void testOsc52HooksClearedByShutdown() {
    Engine t;
    CHECK(t.init(20, 4));
    ClipboardRecorder rec;
    rec.readText = "kept";
    attachClipboard(t, &rec);

    t.engine.shutdown();
    CHECK(t.init(20, 4));
    t.output.clear();
    t.feed(osc52Set("c", "hello"));
    CHECK(rec.writes == 0);
    t.feed(osc52Query("c"));
    CHECK_EQ_STR(t.output, "\x1b]52;c;\x1b\\");
    CHECK(rec.reads == 0);
}

// OSC 8 helpers ------------------------------------------------------------

std::string osc8(std::string_view params, std::string_view uri) {
    std::string out = "\x1b]8;";
    out.append(params);
    out += ';';
    out.append(uri);
    out.append("\x1b\\");
    return out;
}

std::string osc8CloseBel() { return "\x1b]8;;\x07"; }

std::optional<HyperlinkSpan> findLink(const Engine& t, int* x = nullptr,
                                      int* y = nullptr) {
    for (int row = 0; row < t.engine.rows(); ++row) {
        for (int col = 0; col < t.engine.cols(); ++col) {
            std::optional<HyperlinkSpan> link = t.engine.hyperlinkAt(col, row);
            if (!link) continue;
            if (x) *x = col;
            if (y) *y = row;
            return link;
        }
    }
    return std::nullopt;
}

bool hasUri(const Engine& t, std::string_view uri) {
    for (int row = 0; row < t.engine.rows(); ++row) {
        for (int col = 0; col < t.engine.cols(); ++col) {
            const std::optional<HyperlinkSpan> link =
                t.engine.hyperlinkAt(col, row);
            if (link && link->uri == uri) return true;
        }
    }
    return false;
}

bool uriAnywhere(Engine& t, std::string_view uri) {
    for (int offset = 0; offset <= t.engine.historyLines(); ++offset) {
        t.engine.setScrollOffset(offset);
        if (hasUri(t, uri)) {
            t.engine.scrollToBottom();
            return true;
        }
    }
    t.engine.scrollToBottom();
    return false;
}

void testOsc8OpenClose() {
    Engine t;
    CHECK(t.init(20, 4));
    const std::string uri = "http://example.com";
    t.feed(osc8("", uri));
    t.feed("hello");
    t.feed(osc8CloseBel());

    const std::optional<HyperlinkSpan> link = t.engine.hyperlinkAt(0, 0);
    CHECK(link.has_value());
    CHECK(link && link->startCol == 0);
    CHECK(link && link->endCol == 4);
    CHECK(link && link->uri == uri);
    CHECK(t.engine.hyperlinkAt(4, 0).has_value());

    // The cell after the link and every cell after the close are plain.
    CHECK(!t.engine.hyperlinkAt(5, 0).has_value());
    t.feed("plain");
    CHECK(!t.engine.hyperlinkAt(5, 0).has_value());

    // Out-of-range coordinates never throw or invent a link.
    CHECK(!t.engine.hyperlinkAt(-1, 0).has_value());
    CHECK(!t.engine.hyperlinkAt(0, -1).has_value());
    CHECK(!t.engine.hyperlinkAt(20, 0).has_value());
    CHECK(!t.engine.hyperlinkAt(0, 4).has_value());

    // A close without an open link is harmless.
    t.feed(osc8CloseBel());
    CHECK(t.engine.hyperlinkAt(0, 0).has_value());
}

void testOsc8ParamsAndEmptyUri() {
    Engine t;
    CHECK(t.init(20, 4));
    const std::string uri = "https://example.com/a";
    // `id=` is parsed but does not change link identity; unknown parameters
    // are ignored.
    t.feed(osc8("id=42:foo=bar", uri));
    t.feed("ab");
    t.feed(osc8CloseBel());
    const std::optional<HyperlinkSpan> first = t.engine.hyperlinkAt(0, 0);
    CHECK(first.has_value());
    CHECK(first && first->startCol == 0 && first->endCol == 1);
    CHECK(first && first->uri == uri);

    // A later semicolon belongs to the URI, not to the parameter list.
    const std::string withSemicolon = "http://x/a;b";
    t.feed(osc8("id=7", withSemicolon));
    t.feed("cd");
    t.feed(osc8("", ""));  // empty URI closes
    const std::optional<HyperlinkSpan> second = t.engine.hyperlinkAt(2, 0);
    CHECK(second.has_value());
    CHECK(second && second->startCol == 2 && second->endCol == 3);
    CHECK(second && second->uri == withSemicolon);

    t.feed("ef");
    CHECK(!t.engine.hyperlinkAt(4, 0).has_value());
    CHECK(!t.engine.hyperlinkAt(5, 0).has_value());
}

void testOsc8MultiplePerRow() {
    Engine t;
    CHECK(t.init(30, 4));
    t.feed(osc8("", "http://a") + "aa" + osc8CloseBel());
    t.feed(osc8("", "http://b") + "bb" + osc8CloseBel());
    t.feed(osc8("", "http://c") + "cc" + osc8CloseBel());

    const std::optional<HyperlinkSpan> a = t.engine.hyperlinkAt(0, 0);
    const std::optional<HyperlinkSpan> b = t.engine.hyperlinkAt(2, 0);
    const std::optional<HyperlinkSpan> c = t.engine.hyperlinkAt(4, 0);
    CHECK(a && a->uri == "http://a" && a->startCol == 0 && a->endCol == 1);
    CHECK(b && b->uri == "http://b" && b->startCol == 2 && b->endCol == 3);
    CHECK(c && c->uri == "http://c" && c->startCol == 4 && c->endCol == 5);
    CHECK(!t.engine.hyperlinkAt(6, 0).has_value());

    // Opening a new link without closing the previous one ends the previous
    // link at the cursor.
    Engine nested;
    CHECK(nested.init(30, 4));
    nested.feed(osc8("", "http://a") + "aa" + osc8("", "http://b") + "bb" +
                osc8CloseBel());
    const std::optional<HyperlinkSpan> first = nested.engine.hyperlinkAt(0, 0);
    const std::optional<HyperlinkSpan> second = nested.engine.hyperlinkAt(2, 0);
    CHECK(first && first->uri == "http://a" && first->endCol == 1);
    CHECK(second && second->uri == "http://b" && second->startCol == 2);
}

void testOsc8SoftWrap() {
    Engine t;
    CHECK(t.init(10, 4));
    const std::string uri = "https://example.com/wrap";
    t.feed(osc8("", uri));
    t.feed("0123456789abcde");  // 15 cells: 10 + 5
    t.feed(osc8CloseBel());

    const std::optional<HyperlinkSpan> row0 = t.engine.hyperlinkAt(0, 0);
    const std::optional<HyperlinkSpan> row1 = t.engine.hyperlinkAt(0, 1);
    CHECK(row0 && row0->startCol == 0 && row0->endCol == 9);
    CHECK(row1 && row1->startCol == 0 && row1->endCol == 4);
    CHECK(!t.engine.hyperlinkAt(5, 1).has_value());
    CHECK(t.engine.hyperlinkAt(9, 0).has_value());

    // Ending exactly on the last column still includes that cell: the cursor
    // is held there by libvterm's wrap-pending state.
    Engine edge;
    CHECK(edge.init(10, 4));
    edge.feed(osc8("", uri));
    edge.feed("0123456789");
    edge.feed(osc8CloseBel());
    const std::optional<HyperlinkSpan> full = edge.engine.hyperlinkAt(9, 0);
    CHECK(full.has_value());
    CHECK(full && full->startCol == 0 && full->endCol == 9);
    CHECK(!edge.engine.hyperlinkAt(0, 1).has_value());
    // The next plain cell wraps and is not part of the link.
    edge.feed("x");
    CHECK(!edge.engine.hyperlinkAt(0, 1).has_value());
}

void testOsc8SplitAcrossFeeds() {
    const std::string sequence =
        osc8("id=7", "https://example.com/x") + "hi" + osc8CloseBel();
    for (size_t split = 1; split < sequence.size(); ++split) {
        Engine t;
        CHECK(t.init(20, 4));
        t.feed(sequence.substr(0, split));
        t.feed(sequence.substr(split));
        const std::optional<HyperlinkSpan> first = t.engine.hyperlinkAt(0, 0);
        CHECK(first.has_value());
        CHECK(first && first->startCol == 0 && first->endCol == 1);
        CHECK(first && first->uri == "https://example.com/x");
        CHECK(!t.engine.hyperlinkAt(2, 0).has_value());
    }
}

void testOsc8History() {
    Engine t;
    CHECK(t.init(10, 4));
    const std::string uri = "http://history";
    t.feed(osc8("", uri) + "hist" + osc8CloseBel());
    CHECK(hasUri(t, uri));

    // Push the link line into scrollback; the live viewport no longer shows
    // it, but scrolling up must find it with the same URI.
    t.feed("\r\n");
    for (int i = 0; i < 10; ++i) t.feed("line\r\n");
    CHECK(t.engine.historyLines() > 0);
    CHECK(!hasUri(t, uri));
    t.engine.scrollUp(9999);
    int x = -1;
    int y = -1;
    const std::optional<HyperlinkSpan> found = findLink(t, &x, &y);
    CHECK(found.has_value());
    CHECK(found && found->uri == uri);
    CHECK(y >= 0);
    CHECK_EQ_STR(t.row(y), "hist");
    t.engine.scrollToBottom();
}

void testOsc8Eviction() {
    Engine t;
    // The budget is small enough that "more" forces "first" out while the
    // link line survives and has to shift down by one row.
    CHECK(t.init(10, 4, 350));
    const std::string uri = "http://kept";
    t.feed("first\r\n");
    t.feed(osc8("", uri) + "hist" + osc8CloseBel() + "\r\n");
    t.feed("keep\r\n");
    t.feed("tail\r\n");
    t.feed("more\r\n");
    CHECK(t.engine.historyLines() >= 1);
    CHECK(t.engine.historyLines() < 4);
    t.engine.scrollUp(9999);
    int y = -1;
    const std::optional<HyperlinkSpan> kept = findLink(t, nullptr, &y);
    CHECK(kept.has_value());
    CHECK(kept && kept->uri == uri);
    CHECK(y >= 0);
    if (y >= 0) CHECK_EQ_STR(t.row(y), "hist");
    t.engine.scrollToBottom();

    // Once the link's own line is evicted, the interval dies with it.
    for (int i = 0; i < 40; ++i) t.feed("more\r\n");
    CHECK(!uriAnywhere(t, uri));

    // A newer link still works after the old one was evicted.
    const std::string fresh = "http://fresh";
    t.feed(osc8("", fresh) + "new" + osc8CloseBel());
    CHECK(hasUri(t, fresh));

    // With scrollback disabled, a line that scrolls out is discarded rather
    // than saved; the anchors on the surviving rows still follow the text.
    Engine none;
    CHECK(none.init(10, 4, 0));
    none.feed("\r\n");
    none.feed(osc8("", uri) + "hist" + osc8CloseBel());
    none.feed("\r\n");
    none.feed("a\r\n");
    none.feed("b\r\n");
    CHECK(none.engine.historyLines() == 0);
    CHECK_EQ_STR(none.row(0), "hist");
    const std::optional<HyperlinkSpan> shifted = none.engine.hyperlinkAt(0, 0);
    CHECK(shifted.has_value());
    CHECK(shifted && shifted->uri == uri);
}

void testOsc8FullScreenErase() {
    const std::string uri = "http://erase";

    Engine live;
    CHECK(live.init(10, 4));
    live.feed(osc8("", uri) + "live" + osc8CloseBel());
    CHECK(hasUri(live, uri));
    live.feed("\x1b[2J");
    CHECK(!hasUri(live, uri));

    // The erase detector keeps a carry, so a split ED 2 also clears the live
    // intervals.
    Engine split;
    CHECK(split.init(10, 4));
    split.feed(osc8("", uri) + "live" + osc8CloseBel());
    split.feed("\x1b[2");
    split.feed("J");
    CHECK(!hasUri(split, uri));

    // ED 2 clears the live grid only: an interval in saved history survives.
    Engine kept;
    CHECK(kept.init(10, 4));
    kept.feed(osc8("", uri) + "hist" + osc8CloseBel());
    for (int i = 0; i < 10; ++i) kept.feed("line\r\n");
    CHECK(!hasUri(kept, uri));
    kept.feed("\x1b[2J");
    CHECK(uriAnywhere(kept, uri));

    // ED 3 erases the saved lines; live cells and their links survive and
    // re-anchor onto the now-empty history space.
    Engine erased;
    CHECK(erased.init(10, 4));
    const std::string saved = "http://saved";
    const std::string liveUri = "http://live";
    erased.feed(osc8("", saved) + "hist" + osc8CloseBel());
    for (int i = 0; i < 10; ++i) erased.feed("line\r\n");
    erased.feed(osc8("", liveUri) + "now" + osc8CloseBel());
    CHECK(hasUri(erased, liveUri));
    erased.feed("\x1b[3J");
    CHECK(erased.engine.historyLines() == 0);
    CHECK(hasUri(erased, liveUri));
    CHECK(!uriAnywhere(erased, saved));

    // RIS resets the terminal: every interval goes.
    Engine reset;
    CHECK(reset.init(10, 4));
    reset.feed(osc8("", uri) + "gone" + osc8CloseBel());
    CHECK(hasUri(reset, uri));
    reset.feed("\x1b" "c");
    CHECK(!hasUri(reset, uri));
}

void testOsc8AltScreen() {
    const std::string uri = "http://alt";
    Engine t;
    CHECK(t.init(10, 4));
    t.feed(osc8("", uri) + "live" + osc8CloseBel());
    CHECK(hasUri(t, uri));

    // The alternate screen replaces every live cell; its intervals die with
    // the primary live grid and do not come back when the primary is restored.
    t.feed("\x1b[?1049h");
    CHECK(t.engine.modes().altScreen);
    CHECK(!hasUri(t, uri));
    t.feed("\x1b[?1049l");
    CHECK(!t.engine.modes().altScreen);
    CHECK(!hasUri(t, uri));

    // Saved history keeps its links across the switch.
    Engine kept;
    CHECK(kept.init(10, 4));
    kept.feed(osc8("", uri) + "hist" + osc8CloseBel());
    for (int i = 0; i < 10; ++i) kept.feed("line\r\n");
    kept.feed("\x1b[?1049h");
    kept.feed("\x1b[?1049l");
    CHECK(uriAnywhere(kept, uri));
}

void testOsc8Reflow() {
    Engine t;
    CHECK(t.init(20, 6));
    const std::string uri = "https://example.com/long";
    t.feed(osc8("", uri));
    t.feed("012345678901234567890123456789");  // 30 cells: 20 + 10
    t.feed(osc8CloseBel());
    CHECK(t.engine.hyperlinkAt(0, 0).has_value());
    CHECK(t.engine.hyperlinkAt(0, 1).has_value());
    CHECK(!t.engine.hyperlinkAt(0, 2).has_value());

    // Narrowing re-wraps the same logical line into three rows; the link
    // follows the text instead of staying on the old row break.
    t.engine.resize(10, 6);
    CHECK(t.engine.hyperlinkAt(0, 0).has_value());
    CHECK(t.engine.hyperlinkAt(0, 1).has_value());
    CHECK(t.engine.hyperlinkAt(0, 2).has_value());
    CHECK(!t.engine.hyperlinkAt(0, 3).has_value());
    CHECK(t.engine.hyperlinkAt(0, 2) &&
          t.engine.hyperlinkAt(0, 2)->uri == uri);

    // Widening back restores the two-row shape.
    t.engine.resize(20, 6);
    CHECK(t.engine.hyperlinkAt(0, 0).has_value());
    CHECK(t.engine.hyperlinkAt(0, 1).has_value());
    CHECK(!t.engine.hyperlinkAt(0, 2).has_value());
}

void testOsc8Limits() {
    // 4096 links are tracked; the next one is dropped without disturbing the
    // previous ones. Each link sits on its own line so the last few are still
    // visible at the bottom.
    Engine count;
    CHECK(count.init(8, 4));
    const std::string uri = "http://n";
    for (int i = 0; i < 4097; ++i) {
        count.feed(osc8("", uri));
        count.feed("x");
        count.feed(osc8CloseBel());
        count.feed("\r\n");
    }
    // The last written line is the dropped 4097th link; the one above it
    // survived.
    int seen = 0;
    bool lastLinked = true;
    bool previousLinked = false;
    for (int y = 0; y < count.engine.rows(); ++y) {
        const Cell cell = count.engine.cell(0, y);
        if (cell.cp != 'x') continue;
        ++seen;
        previousLinked = lastLinked;
        lastLinked = count.engine.hyperlinkAt(0, y).has_value();
    }
    CHECK(seen >= 2);
    CHECK(!lastLinked);
    CHECK(previousLinked);

    // Exactly the cap is accepted; one byte more is dropped.
    const std::string atLimit =
        "https://" + std::string(kMaxHyperlinkUriBytes - 8, 'a');
    CHECK(atLimit.size() == kMaxHyperlinkUriBytes);
    Engine limit;
    CHECK(limit.init(8, 4));
    limit.feed(osc8("", atLimit) + "x" + osc8CloseBel());
    CHECK(limit.engine.hyperlinkAt(0, 0).has_value());

    const std::string overLimit = atLimit + "b";
    CHECK(overLimit.size() == kMaxHyperlinkUriBytes + 1);
    Engine over;
    CHECK(over.init(8, 4));
    over.feed(osc8("", overLimit) + "x" + osc8CloseBel());
    CHECK(!over.engine.hyperlinkAt(0, 0).has_value());
}

void testOsc8InvalidInput() {
    Engine t;
    CHECK(t.init(20, 4));

    // Non-http(s)/ftp/file schemes stay plain text.
    const std::string schemes[] = {"javascript:alert(1)", "mailto:a@b",
                                   "data:text/plain,hi", "example.com"};
    for (const std::string& scheme : schemes) {
        t.feed(osc8("", scheme) + "x" + osc8CloseBel());
        CHECK(!hasUri(t, scheme));
    }

    // A payload without the parameter/URI separator is ignored.
    t.feed("\x1b]8;id=1\x07");
    t.feed("\x1b]8;id=2;http://still-open\x07ok\x1b]8;;\x07");
    CHECK(hasUri(t, "http://still-open"));

    // Unterminated and oversized sequences neither crash nor stall the
    // stream: the bytes are discarded until the terminator, then normal
    // output continues.
    Engine huge;
    CHECK(huge.init(20, 4));
    huge.feed("\x1b]8;;");
    const std::string bytes(10000, 'a');
    for (size_t i = 0; i < bytes.size(); i += 1000) {
        huge.feed(std::string_view(bytes).substr(i, 1000));
    }
    huge.feed("\x07");
    huge.feed("ok");
    CHECK_EQ_STR(huge.row(0), "ok");
    CHECK(!findLink(huge).has_value());

    // A truncated sequence followed by ordinary output is buffered until its
    // terminator; no link is fabricated.
    Engine partial;
    CHECK(partial.init(20, 4));
    partial.feed("\x1b]8;;http://never-terminated");
    partial.feed("\x07");
    CHECK(!findLink(partial).has_value());
    partial.feed("tail");
    CHECK_EQ_STR(partial.row(0), "tail");
}


// Compact history lines keep the complete cell state: text, per-cell style
// runs, background-coloured trailing spaces (not trimmed) and default trailing
// blanks (trimmed). Compare every cell against the live grid as the reference.
void testCompactHistoryStylesAndTrimming() {
    const std::string styled =
        "\x1b[1;31mab\x1b[0m \x1b[44;32m  \x1b[0m   ";

    Engine ref;
    CHECK(ref.init(12, 2));
    ref.feed(styled);

    Engine t;
    CHECK(t.init(12, 2));
    t.feed(styled);
    t.feed("\r\n\r\n");
    CHECK(t.engine.historyLines() >= 1);
    t.engine.scrollUp(99);
    CHECK(t.engine.scrollOffset() == t.engine.historyLines());

    // The history row matches the reference live row cell-for-cell, including
    // the bold/red prefix, the green-on-blue spaces (retained even at the
    // end) and the default blanks after the trimmed tail.
    for (int x = 0; x < 12; ++x) {
        CHECK(sameCell(t.engine.cell(x, 0), ref.engine.cell(x, 0)));
    }
    const std::span<const Cell> hist = t.engine.row(0);
    const std::span<const Cell> live = ref.engine.row(0);
    CHECK(hist.size() == 12);
    CHECK(live.size() == 12);
    for (int x = 0; x < 12; ++x) {
        CHECK(sameCell(hist[static_cast<size_t>(x)],
                       live[static_cast<size_t>(x)]));
    }
    CHECK(t.engine.cell(0, 0).flags & kCellBold);
    CHECK(t.engine.cell(0, 0).fg.kind() == Color::kPalette);
    CHECK(t.engine.cell(3, 0).bg.kind() == Color::kPalette);
    CHECK(t.engine.cell(4, 0).bg.kind() == Color::kPalette);
    CHECK(sameCell(t.engine.cell(11, 0), Cell{}));

    // The stored trailing blanks of the history line are padded back for
    // row(), while toUtf8() trims trailing spaces exactly as the live grid.
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 11, 0),
                 ref.engine.toUtf8(0, 0, 11, 0));
}

// Wide cells, combining marks, soft wraps and style runs all survive the
// compact history encoding and the selection/search/copy paths.
void testCompactHistoryWideCombiningWrap() {
    const std::string wrapped = "你好 e\xCC\x81xy";

    Engine ref;
    CHECK(ref.init(5, 2));
    ref.feed(wrapped);
    CHECK(ref.engine.rowWrapped(1));

    Engine t;
    CHECK(t.init(5, 2));
    t.feed(wrapped);
    t.feed("\r\n\r\n\r\n");
    CHECK(t.engine.historyLines() >= 2);
    t.engine.scrollUp(99);

    // Both wrapped rows now live in scrollback; row 1 is the continuation.
    CHECK(!t.engine.rowWrapped(0));
    CHECK(t.engine.rowWrapped(1));
    for (int x = 0; x < 5; ++x) {
        CHECK(sameCell(t.engine.cell(x, 0), ref.engine.cell(x, 0)));
        CHECK(sameCell(t.engine.cell(x, 1), ref.engine.cell(x, 1)));
    }
    CHECK(t.engine.cell(0, 0).width() == 2);
    CHECK(t.engine.cell(1, 0).isWideRight());
    checkCluster(t, 0, 1, {'e', 0x0301});
    CHECK(t.engine.cellCluster(0, 0).empty());  // wide left has no cluster
    CHECK(t.engine.cellCluster(1, 0).empty());  // wide right has no cluster

    // Copy keeps the soft-wrap seam, including the blank before the wrap.
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 4, 1),
                 ref.engine.toUtf8(0, 0, 4, 1));
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 4, 1), "你好 e\xCC\x81xy");
    CHECK_EQ_STR(t.engine.toUtf8Absolute(0, 0, 4, 1), "你好 e\xCC\x81xy");
    CHECK_EQ_STR(t.engine.toUtf8Absolute(2, 0, 1, 1), "好 e\xCC\x81x");

    // Search still crosses the soft wrap in history and addresses the match
    // in absolute rows/columns.
    const std::vector<SearchMatch> match = t.engine.search("好 e");
    CHECK(match.size() == 1);
    if (match.size() == 1) {
        CHECK(match[0].row == 0 && match[0].startCol == 2);
        CHECK(match[0].endRow == 1 && match[0].endCol == 0);
    }
}

// Wide and combining cells, plus their styles, survive the resize path that
// pops a history line back into the live grid.
void testCompactHistoryPoplineRoundTrip() {
    const std::string line =
        "\x1b[1;31mred\x1b[0m 你好 e\xCC\x81\x1b[44m \x1b[0m";

    Engine ref;
    CHECK(ref.init(12, 3));
    ref.feed(line);

    Engine popped;
    CHECK(popped.init(12, 3));
    popped.feed(line);
    popped.feed("\r\n\r\n\r\n");
    CHECK(popped.engine.historyLines() >= 1);
    popped.engine.scrollUp(99);
    for (int x = 0; x < 12; ++x) {
        CHECK(sameCell(popped.engine.cell(x, 0), ref.engine.cell(x, 0)));
    }
    checkCluster(popped, 9, 0, {'e', 0x0301});

    popped.engine.scrollToBottom();
    popped.engine.resize(12, 6);
    CHECK(popped.engine.historyLines() == 0);
    // libvterm rebuilds the right half of a wide cell itself (pos.col steps by
    // width), so compare those halves by shape and every other cell by value.
    for (int x = 0; x < 12; ++x) {
        const Cell expected = ref.engine.cell(x, 0);
        const Cell actual = popped.engine.cell(x, 0);
        if (expected.isWideRight()) {
            CHECK(actual.isWideRight());
            CHECK(actual.cp == expected.cp);
            CHECK(actual.width() == expected.width());
        } else {
            CHECK(sameCell(actual, expected));
        }
    }
    checkCluster(popped, 9, 0, {'e', 0x0301});
    CHECK(popped.engine.cell(4, 0).width() == 2);
    CHECK(popped.engine.cell(5, 0).isWideRight());
    CHECK(popped.engine.cell(6, 0).width() == 2);
    CHECK(popped.engine.cell(7, 0).isWideRight());
    CHECK(popped.engine.cell(0, 0).flags & kCellBold);
}

// A compact history line keeps its styles, wide cells and clusters while the
// alternate screen is active, and the alternate grid never adds history.
void testCompactHistoryAlternateScreen() {
    const std::string line = "\x1b[1;32m你好\x1b[0m e\xCC\x81";

    Engine t;
    CHECK(t.init(8, 2));
    t.feed(line);
    t.feed("\r\n\r\n");
    CHECK(t.engine.historyLines() >= 1);
    const int savedLines = t.engine.historyLines();

    t.feed("\x1b[?1049h");
    CHECK(t.engine.modes().altScreen);
    t.feed("alt\r\nmore\r\n");
    CHECK(t.engine.historyLines() == savedLines);
    t.engine.scrollUp(5);
    CHECK(t.engine.scrollOffset() == 0);

    t.feed("\x1b[?1049l");
    CHECK(!t.engine.modes().altScreen);
    CHECK(t.engine.historyLines() == savedLines);
    t.engine.scrollUp(99);
    CHECK(t.engine.cell(0, 0).cp == 0x4F60);
    CHECK(t.engine.cell(0, 0).width() == 2);
    CHECK(t.engine.cell(0, 0).flags & kCellBold);
    CHECK(t.engine.cell(0, 0).fg.kind() == Color::kPalette);
    CHECK(t.engine.cell(1, 0).isWideRight());
    checkCluster(t, 5, 0, {'e', 0x0301});
    CHECK_EQ_STR(t.engine.toUtf8(0, 0, 7, 0), "你好 e\xCC\x81");
}

// History eviction migrates both kinds of absolute-row anchors (OSC 133
// command marks and OSC 8 links) alongside compact lines.
void testCompactHistoryEvictionAnchors() {
    Engine t;
    CHECK(t.init(10, 3, 400));

    // Prompt mark on the first row, then a linked row, then enough filler to
    // evict the mark's row while the linked row survives and shifts up.
    t.feed("\x1b]133;A\x07keepA\r\n");
    t.feed(osc8("", "http://compact") + "hist" + osc8CloseBel());
    t.feed("\r\n");
    t.feed("\x1b]133;A\x07keepB\r\n");
    for (int i = 0; i < 3; ++i) {
        t.feed("filler" + std::to_string(i) + "\r\n");
    }
    CHECK(t.engine.evictedLines() >= 1);
    CHECK(t.engine.historyLines() >= 1);

    // The surviving labels have marks/links exactly on their text rows, and
    // every mark still lies inside the buffer and stays ascending.
    const int hist = t.engine.historyLines();
    const int total = hist + t.engine.rows();
    int previous = -1;
    for (const CommandMark& mark : t.engine.commandMarks()) {
        CHECK(mark.row >= 0 && mark.row < total);
        CHECK(mark.row >= previous);
        previous = mark.row;
    }
    const int rowB = rowOfText(t, "keepB");
    CHECK(rowB >= 0);
    if (rowB >= 0) CHECK(markRow(t, 0, MarkEvent::PromptStart) == rowB);

    // The linked row was later than the evicted mark row; scroll up to find
    // it and verify the link moved with its text after eviction.
    t.engine.scrollUp(9999);
    int linkX = -1;
    int linkY = -1;
    const std::optional<HyperlinkSpan> found = findLink(t, &linkX, &linkY);
    CHECK(found.has_value());
    if (found) {
        CHECK(found->uri == "http://compact");
        CHECK(linkX == 0);
        CHECK_EQ_STR(t.row(linkY), "hist");
    }

    // A link that starts on an evicted row keeps its surviving suffix, and
    // its start clamps to row 0.
    Engine span;
    CHECK(span.init(4, 2, 400));
    span.feed("\x1b]133;A\x07p1\r\n");
    span.feed(osc8("", "http://span") + "abcd");
    span.feed("efgh" + osc8CloseBel());
    span.feed("\r\n");
    for (int i = 0; i < 3; ++i) span.feed("tail\r\n");
    CHECK(span.engine.evictedLines() >= 2);
    span.engine.scrollUp(9999);
    const std::optional<HyperlinkSpan> suffix =
        findLink(span, &linkX, &linkY);
    CHECK(suffix.has_value());
    if (suffix) {
        CHECK(suffix->uri == "http://span");
        CHECK_EQ_STR(span.row(linkY), "efgh");
    }
}

// Long-running scrolling with varying compact lines reuses evicted buffers:
// content and anchors stay correct and steady-state heap use does not grow.
void testCompactHistoryBufferReuse() {
    Engine t;
    CHECK(t.init(20, 3, 4096));
    const std::string line = "\x1b[1;36mline-x\x1b[0m 你好 e\xCC\x81";

    // Warm up to steady state.
    for (int i = 0; i < 400; ++i) {
        t.feed(line);
        t.feed("\r\n");
    }
    CHECK(t.engine.historyLines() > 0);
    const uint64_t evictedBefore = t.engine.evictedLines();
    CHECK(evictedBefore > 0);

#if defined(__GLIBC__)
    const size_t heapBefore = mallinfo2().uordblks;
#endif
    for (int i = 0; i < 2000; ++i) {
        t.feed(line);
        t.feed("\r\n");
    }
#if defined(__GLIBC__)
    const size_t heapAfter = mallinfo2().uordblks;
    CHECK(heapAfter <= heapBefore + 64u * 1024u);
#endif
    CHECK(t.engine.evictedLines() > evictedBefore);
    CHECK(t.engine.historyLines() > 0);
    CHECK(rowOfText(t, "line-x") >= 0);

    // Scrolling and copying the churned history stays consistent.
    t.engine.scrollUp(9999);
    CHECK(t.engine.scrollOffset() == t.engine.historyLines());
    const std::string copy =
        t.engine.toUtf8Absolute(0, 0, 19, t.engine.historyLines() +
                                                t.engine.rows() - 1);
    CHECK(copy.find("line-x") != std::string::npos);
    CHECK(copy.find("你好") != std::string::npos);
    t.engine.scrollToBottom();
}

// A line that exceeds a tiny scrollback budget must not poison the compact
// line buffer pool with its oversized allocation: later short lines still fit
// and reach history.
void testCompactHistorySmallLimitPool() {
    Engine t;
    CHECK(t.init(80, 2, 1000));
    std::string styled;
    for (int i = 0; i < 80; ++i) {
        styled += (i % 2 == 0) ? "\x1b[31ma" : "\x1b[32ma";
    }
    styled += "\x1b[0m";
    t.feed(styled);
    t.feed("\r\n\r\n");
    CHECK(t.engine.historyLines() == 0);

    for (int i = 0; i < 12; ++i) {
        t.feed("ok");
        t.feed("\r\n");
    }
    CHECK(t.engine.historyLines() > 0);
    t.engine.scrollUp(9999);
    CHECK_EQ_STR(t.row(0), "ok");
    t.engine.scrollToBottom();
}

// The hidden/idle trim only drops spare capacities: live marks, hyperlinks,
// search results and the screen must survive unchanged.
void testReleaseIdleMemoryPreservesState() {
    Engine t;
    CHECK(t.init(30, 8));
    t.feed(osc8("", "https://example.com/x"));
    t.feed("linked");
    t.feed(osc8CloseBel());
    t.feed("\r\n");
    feedCommandRound(t, "P>", "out", 0);
    CHECK(t.engine.hyperlinkAt(0, 0).has_value());
    const size_t marksBefore = t.engine.commandMarks().size();
    const int promptRow = markRow(t, 0, MarkEvent::PromptStart);
    const size_t matchesBefore = t.engine.search("out").size();
    CHECK(marksBefore > 0);
    CHECK(promptRow >= 0);
    CHECK(matchesBefore > 0);

    t.engine.releaseIdleMemory();
    CHECK(t.engine.commandMarks().size() == marksBefore);
    CHECK(markRow(t, 0, MarkEvent::PromptStart) == promptRow);
    CHECK(t.engine.search("out").size() == matchesBefore);
    const std::optional<HyperlinkSpan> link = t.engine.hyperlinkAt(0, 0);
    CHECK(link.has_value());
    CHECK(link && link->uri == "https://example.com/x");

    // Output after a reclaim still anchors marks and links normally.
    t.feed("\r\n");
    t.feed(osc8("", "https://example.com/y"));
    t.feed("next");
    t.feed(osc8CloseBel());
    CHECK(!t.engine.search("next").empty());
}

}  // namespace

int main() {
    testScrollbackViewport();
    testScrollbackByteLimit();
    testScrollSticksToText();
    testSoftWrap();
    testTrailingBlanksAndNewlines();
    testSelectionAcrossHistory();
    testAbsoluteSelectionText();
    testAbsoluteSelectionSoftWrap();
    testAbsoluteSelectionWrapBlanks();
    testAbsoluteSelectionWideAndHistory();
    testSelectionEvictionCounter();
    testWideCharacters();
    testUtf8RoundTrip();
    testAltScreenHasNoScrollback();
    testResizeKeepsHistorySane();
    testTitleAndBell();
    testPasteUsesPtyOutput();
    testOptionKeyModeNative();
    testOptionKeyModeMacCompose();
    testOptionKeyModeMacMeta();
    testOptionKeyModeModifiedArrows();
    testCtrlLegacyControlBytes();
    testCtrlLegacyControlBytesAllModes();
    testCmdEditKeysMac();
    testCmdEditKeysNative();
    testKittyKeyboardStack();
    testKittyKeyboardStackDepth();
    testKittyKeyboardEncoding();
    testKittyKeyboardOptionModes();
    testModifyOtherKeysLevel2();
    testKeyboardProtocolPriority();
    testKeyboardProtocolAltScreen();
    testKeyboardProtocolsReset();
    testKeyboardProtocolsSplitFeeds();
    testRowSpanLiveRows();
    testRowSpanHistoryAndWide();
    testRowSpanOutOfRangeAndRefresh();
    testSearchAsciiCaseInsensitive();
    testSearchWideCells();
    testSearchDoesNotCrossHardBreaks();
    testSearchCrossesSoftWrap();
    testSearchCrossesThreeRows();
    testSearchKeepsSeamBlanks();
    testSearchAcrossHistoryBoundary();
    testSearchWideCellsAcrossWrap();
    testSearchOverlappingMatches();
    testSearchHistoryAndLiveRows();
    testSearchRevealRow();
    testSearchResultLimit();
    testSearchResultLimitAcrossWraps();
    testSetScrollOffset();
    testGraphemeClusterLive();
    testGraphemeClusterWideCells();
    testGraphemeClusterZwj();
    testGraphemeClusterInvalidation();
    testGraphemeClusterHistory();
    testGraphemeClusterCacheCap();
    testKittyGraphics();
    testKittyGraphicsAbortedApc();
    testGraphicsEpochIdentity();
    testSixelGraphics();
    testGraphicsClearing();
    testGraphicsPartialEraseClears();
    testGraphicsPlacementCap();
    testGraphicsImageLru();
    testGraphicsReleaseOnScrollbackAndReleaseGraphics();
    testPlainTextSessionNoGraphicsBudget();
    testCommandMarksRecordEvents();
    testCommandMarksResizeReflow();
    testCommandMarksHistoryEviction();
    testCommandMarksAltScreen();
    testCommandMarksClearScrollback();
    testClearScrollbackMethod();
    testRailJumpKeepsTextAnchored();
    testCommandMarksMalformed();
    testCommandInputTextSingleLine();
    testCommandInputTextDoubleEmitter();
    testCommandInputTextEmptyInput();
    testCommandInputTextWrapsAndJoins();
    testCommandInputTextWideAndCombining();
    testCommandInputTextDegenerate();
    testCommandOutputTextTail();
    testCommandOutputTextWraps();
    testCommandOutputTextKeepsTailWindow();
    testCommandOutputTextStopsAtNextPrompt();
    testCommandOutputTextDoubleEmitter();
    testCommandOutputTextDegenerate();
    testOsc7FileUrl();
    testOsc7Fragmented();
    testOsc7PercentDecoding();
    testOsc7RejectsMalformed();
    testOsc7LengthLimits();
    testOsc7AltScreenAndReinit();
    testOsc9Notification();
    testOsc777Notification();
    testNotificationFragments();
    testNotificationTruncation();
    testNotificationQueueLimit();
    testNotificationInvalidPayload();
    testNotificationDrain();
    testOsc52WritesDecodedText();
    testOsc52FragmentedWrite();
    testOsc52Targets();
    testOsc52Modes();
    testOsc52SizeLimit();
    testOsc52HooksClearedByShutdown();
    testOsc8OpenClose();
    testOsc8ParamsAndEmptyUri();
    testOsc8MultiplePerRow();
    testOsc8SoftWrap();
    testOsc8SplitAcrossFeeds();
    testOsc8History();
    testOsc8Eviction();
    testOsc8FullScreenErase();
    testOsc8AltScreen();
    testOsc8Reflow();
    testOsc8Limits();
    testOsc8InvalidInput();
    testCompactHistoryStylesAndTrimming();
    testCompactHistoryWideCombiningWrap();
    testCompactHistoryPoplineRoundTrip();
    testCompactHistoryAlternateScreen();
    testCompactHistoryEvictionAnchors();
    testCompactHistoryBufferReuse();
    testCompactHistorySmallLimitPool();
    testReleaseIdleMemoryPreservesState();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all terminal tests passed\n");
    return EXIT_SUCCESS;
}
