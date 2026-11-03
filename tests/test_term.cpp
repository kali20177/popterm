// Terminal-core tests: parse real byte streams through libvterm and check the
// scrollback viewport, soft-wrap info and text extraction the renderer and
// clipboard rely on.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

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
    // Every full line is about 130 bytes (overhead + five cells); two lines
    // must not fit into 200 bytes.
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

}  // namespace

int main() {
    testScrollbackViewport();
    testScrollbackByteLimit();
    testScrollSticksToText();
    testSoftWrap();
    testTrailingBlanksAndNewlines();
    testSelectionAcrossHistory();
    testWideCharacters();
    testUtf8RoundTrip();
    testAltScreenHasNoScrollback();
    testResizeKeepsHistorySane();
    testTitleAndBell();
    testPasteUsesPtyOutput();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all terminal tests passed\n");
    return EXIT_SUCCESS;
}
