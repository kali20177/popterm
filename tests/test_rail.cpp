// Marker rail core: command pairing, the visibility predicate and the dash
// layout. No SDL, no window.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "core/CommandMark.h"
#include "core/GridGeometry.h"
#include "core/Rail.h"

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

CommandMark mark(int row, MarkEvent event, int exitCode = 0, int col = 0) {
    return CommandMark{row, event, exitCode, col};
}

// ---------------------------------------------------------------------------
// Pairing: one RailCommand per PromptStart, exit code from the first
// CommandDone before the next PromptStart.
// ---------------------------------------------------------------------------

void testPairingAdjacentCommands() {
    const std::vector<CommandMark> marks = {
        mark(5, MarkEvent::PromptStart),   mark(6, MarkEvent::PromptEnd),
        mark(7, MarkEvent::CommandStart),  mark(9, MarkEvent::CommandDone, 0),
        mark(12, MarkEvent::PromptStart),  mark(13, MarkEvent::PromptEnd),
        mark(14, MarkEvent::CommandStart), mark(20, MarkEvent::CommandDone, 3),
    };
    const std::vector<RailCommand> commands = pairRailCommands(marks);
    CHECK(commands.size() == 2);
    CHECK(commands[0].row == 5);
    CHECK(commands[0].done && commands[0].exitCode == 0);
    CHECK(commands[1].row == 12);
    CHECK(commands[1].done && commands[1].exitCode == 3);
}

void testPairingIgnoresMarksBeforeFirstPrompt() {
    // Leading marks belong to no command: a replayed D is an orphan without
    // an open C, a C with no prompt context is bogus, and a prompt that
    // never reaches a C is an idle prompt, not a command.
    const std::vector<CommandMark> orphanD = {
        mark(2, MarkEvent::CommandDone, 7),
        mark(3, MarkEvent::PromptEnd),
        mark(5, MarkEvent::PromptStart),
    };
    CHECK(pairRailCommands(orphanD).empty());

    const std::vector<CommandMark> bogusC = {
        mark(1, MarkEvent::CommandStart),
        mark(2, MarkEvent::CommandDone, 4),
    };
    CHECK(pairRailCommands(bogusC).empty());
}

void testPairingUnterminatedLastCommand() {
    // A(5) never reaches a C: an idle prompt, no dash. The C at 12 opens the
    // only real command, which has no D yet: anchored and running.
    const std::vector<CommandMark> marks = {
        mark(5, MarkEvent::PromptStart),
        mark(8, MarkEvent::CommandDone, 0),
        mark(10, MarkEvent::PromptStart),
        mark(12, MarkEvent::CommandStart),
    };
    const std::vector<RailCommand> commands = pairRailCommands(marks);
    CHECK(commands.size() == 1);
    CHECK(commands[0].row == 10);
    CHECK(!commands[0].done);
}

void testPairingFirstDoneWins() {
    // The first D after the C carries the exit code; a duplicate D (two
    // emitter hooks) must not overwrite it, and an orphan D between prompts
    // must not be copied into the next command either.
    const std::vector<CommandMark> marks = {
        mark(1, MarkEvent::PromptStart),
        mark(3, MarkEvent::CommandStart),
        mark(4, MarkEvent::CommandDone, 0),
        mark(5, MarkEvent::CommandDone, 9),
        mark(6, MarkEvent::PromptStart),
        mark(7, MarkEvent::CommandDone, 2),
        mark(8, MarkEvent::CommandStart),
        mark(9, MarkEvent::CommandDone, 2),
    };
    const std::vector<RailCommand> commands = pairRailCommands(marks);
    CHECK(commands.size() == 2);
    CHECK(commands[0].done && commands[0].exitCode == 0);
    CHECK(commands[1].done && commands[1].exitCode == 2);
}

void testPairingAdjacentPromptsAndEmpty() {
    CHECK(pairRailCommands({}).empty());

    // Prompts that never reach a C draw no dash: back-to-back A marks (two
    // emitter hooks), an idle prompt with only a B, and a trailing prompt
    // the user has not executed from yet are all invisible to the rail.
    const std::vector<CommandMark> doubleA = {
        mark(1, MarkEvent::PromptStart),
        mark(1, MarkEvent::PromptStart),
    };
    CHECK(pairRailCommands(doubleA).empty());

    const std::vector<CommandMark> idlePrompt = {
        mark(1, MarkEvent::PromptStart),
        mark(1, MarkEvent::PromptEnd),
        mark(3, MarkEvent::PromptStart),
    };
    CHECK(pairRailCommands(idlePrompt).empty());

    const std::vector<CommandMark> trailingPrompt = {
        mark(1, MarkEvent::PromptStart),
        mark(2, MarkEvent::CommandStart),
        mark(3, MarkEvent::CommandDone, 0),
        mark(5, MarkEvent::PromptStart),
    };
    const std::vector<RailCommand> one = pairRailCommands(trailingPrompt);
    CHECK(one.size() == 1);
    CHECK(one[0].row == 1 && one[0].done && one[0].exitCode == 0);
}

// Regression for the real double-emitter round trip captured from a user's
// shell (our snippet alongside omz termsupport): every event arrives in
// duplicated, interleaved clusters -- A D A B B around prompt boundaries,
// C C ... D D straddling them, an orphan D between prompts -- and exactly
// three commands must survive with their own exit codes.
void testPairingDoubleEmitterStream() {
    const std::vector<CommandMark> marks = {
        mark(0, MarkEvent::PromptStart),
        mark(0, MarkEvent::CommandDone, 0),
        mark(0, MarkEvent::PromptStart),
        mark(0, MarkEvent::PromptEnd, 0, 13),
        mark(0, MarkEvent::PromptEnd, 0, 13),
        mark(1, MarkEvent::CommandStart),
        mark(1, MarkEvent::CommandStart),
        mark(1, MarkEvent::CommandDone, 0),
        mark(1, MarkEvent::PromptStart),
        mark(1, MarkEvent::CommandDone, 3),
        mark(1, MarkEvent::PromptStart),
        mark(1, MarkEvent::PromptEnd, 0, 13),
        mark(1, MarkEvent::PromptEnd, 0, 13),
        mark(2, MarkEvent::CommandStart),
        mark(2, MarkEvent::CommandStart),
        mark(2, MarkEvent::CommandDone, 3),
        mark(2, MarkEvent::PromptStart),
        mark(2, MarkEvent::CommandDone, 3),
        mark(2, MarkEvent::PromptStart),
        mark(2, MarkEvent::PromptEnd, 0, 13),
        mark(2, MarkEvent::PromptEnd, 0, 13),
        mark(3, MarkEvent::CommandStart),
        mark(3, MarkEvent::CommandStart),
    };
    const std::vector<RailCommand> commands = pairRailCommands(marks);
    CHECK(commands.size() == 3);
    CHECK(commands[0].row == 0);
    CHECK(commands[0].done && commands[0].exitCode == 0);
    CHECK(commands[1].row == 1);
    CHECK(commands[1].done && commands[1].exitCode == 3);
    CHECK(commands[2].row == 2);
    CHECK(!commands[2].done);
}

// ---------------------------------------------------------------------------
// Visibility: the boolean conjunction plus the one-screen rule -- the rail
// only appears when the scrollable history exceeds one viewport (at exactly
// one screen and below it stays hidden, per the spec's 条件式浮现) and the
// session has at least two commands (a one-row ladder is not a navigator).
// ---------------------------------------------------------------------------

void testVisibilityCombinations() {
    const int viewportRows = 24;
    for (int mask = 0; mask < 8; ++mask) {
        const bool altScreen = (mask & 1) != 0;
        const bool anchors = (mask & 2) != 0;
        const bool show = (mask & 4) != 0;
        // No history, exactly one screen, one past the screen: only the last
        // crosses the threshold.
        const int histories[] = {0, viewportRows, viewportRows + 1};
        for (const int historyLines : histories) {
            const bool expected = !altScreen && historyLines > viewportRows &&
                                  anchors && show;
            CHECK(railVisible(altScreen, historyLines, viewportRows,
                              anchors ? 3 : 0, 80, show) == expected);
        }
    }
    // A zero-row viewport is degenerate (the engine always has rows): any
    // scrollable history exceeds it, no history never shows.
    CHECK(railVisible(false, 10, 0, 3, 80, true));
    CHECK(!railVisible(false, 0, 0, 3, 80, true));
    // One command is a stray mark, not a ladder; two make a navigator.
    CHECK(!railVisible(false, viewportRows + 1, viewportRows, 1, 80, true));
    CHECK(railVisible(false, viewportRows + 1, viewportRows, 2, 80, true));
    // A narrow split pane hides the rail: the 30 px right-edge chrome would
    // cover too much of a 20-column pane.
    CHECK(!railVisible(false, viewportRows + 1, viewportRows, 3,
                       kRailMinPaneCols - 1, true));
    CHECK(railVisible(false, viewportRows + 1, viewportRows, 3,
                      kRailMinPaneCols, true));
}

// ---------------------------------------------------------------------------
// Hover growth: one resting width for every mark, smoothly grown by hover.
// ---------------------------------------------------------------------------

void testRailDashWidth() {
    CHECK(railDashWidth(0.0f) == static_cast<float>(kRailMarkWidthPx));
    CHECK(railDashWidth(1.0f) == static_cast<float>(kRailMarkHoverWidthPx));
    CHECK(railDashWidth(-1.0f) == static_cast<float>(kRailMarkWidthPx));
    CHECK(railDashWidth(2.0f) == static_cast<float>(kRailMarkHoverWidthPx));
    const float mid = railDashWidth(0.5f);
    CHECK(mid > static_cast<float>(kRailMarkWidthPx));
    CHECK(mid < static_cast<float>(kRailMarkHoverWidthPx));
    CHECK(std::abs(mid - (static_cast<float>(kRailMarkWidthPx) +
                          static_cast<float>(kRailMarkHoverWidthPx)) * 0.5f) <
          1e-4f);
}

void testRailHoverAnimation() {
    RailHoverAnimation anim;
    CHECK(!anim.advance(1000, -1));
    CHECK(!anim.animating());
    CHECK(anim.value(0) == 0.0f);

    // The first call with a target reports the retarget but takes no step
    // yet (zero elapsed time); subsequent ticks ease towards 1.
    CHECK(anim.advance(1000, 1));
    CHECK(anim.value(1) == 0.0f);
    CHECK(anim.advance(1016, 1));
    const float first = anim.value(1);
    CHECK(first > 0.0f && first < 1.0f);
    CHECK(anim.animating());
    CHECK(anim.advance(1032, 1));
    const float second = anim.value(1);
    CHECK(second > first && second < 1.0f);

    // Moving to another row shrinks the old mark and grows the new one in
    // the same step; untouched commands stay at rest.
    CHECK(anim.advance(1048, 2));
    CHECK(anim.value(1) < second);
    CHECK(anim.value(2) > 0.0f && anim.value(2) < 1.0f);
    CHECK(anim.value(0) == 0.0f);

    uint64_t t = 1048;
    for (int i = 0; i < 64 && anim.animating(); ++i) {
        t += 16;
        anim.advance(t, 2);
    }
    CHECK(!anim.animating());
    CHECK(anim.value(2) == 1.0f);
    CHECK(anim.value(1) == 0.0f);

    // Leaving the rail eases the mark back to the resting width.
    CHECK(anim.advance(t + 16, -1));
    CHECK(anim.value(2) > 0.0f && anim.value(2) < 1.0f);
    for (int i = 0; i < 64 && anim.animating(); ++i) {
        t += 16;
        anim.advance(t, -1);
    }
    CHECK(!anim.animating());
    CHECK(anim.value(2) == 0.0f);

    // reset forgets in-flight values and restarts the clock.
    anim.advance(t + 16, 3);
    anim.advance(t + 32, 3);
    CHECK(anim.value(3) > 0.0f);
    anim.reset();
    CHECK(!anim.animating());
    CHECK(anim.value(3) == 0.0f);
    CHECK(anim.advance(5000, 3));
    CHECK(anim.value(3) == 0.0f);

    // Exponential easing is frame-rate independent: ten 10 ms steps land
    // where one 100 ms step does.
    RailHoverAnimation coarse;
    RailHoverAnimation fine;
    coarse.advance(0, -1);
    fine.advance(0, -1);
    coarse.advance(0, 5);
    fine.advance(0, 5);
    coarse.advance(100, 5);
    for (int i = 1; i <= 10; ++i) fine.advance(static_cast<uint64_t>(i * 10), 5);
    CHECK(std::abs(coarse.value(5) - fine.value(5)) < 1e-4f);
}

// ---------------------------------------------------------------------------
// Layout: a fixed-pitch ladder, one row per command, centred in the track.
// ---------------------------------------------------------------------------

void testLayoutDegenerate() {
    const Rect track{0, 0, kRailWidthPx, 400};
    const std::vector<RailCommand> one = {{0, 0, true}};
    const std::vector<RailCommand> none{};

    CHECK(layoutMarkerRail(Rect{}, 0, one).dashes.empty());
    CHECK(layoutMarkerRail(Rect{0, 0, 0, 400}, 0, one).dashes.empty());
    CHECK(layoutMarkerRail(Rect{0, 0, kRailWidthPx, 0}, 0, one).dashes.empty());
    // A one-row ladder is not a navigator: fewer than two commands hides it.
    const MarkerRailOverlay solo = layoutMarkerRail(track, 0, one);
    CHECK(solo.dashes.empty());
    CHECK(!solo.visible());
    CHECK(layoutMarkerRail(track, 0, none).dashes.empty());

    // A multi-command track too short to show two rows is hidden (the
    // short-pane case in a split layout).
    const std::vector<RailCommand> two = {{0, 0, true}, {10, 0, true}};
    CHECK(layoutMarkerRail(Rect{0, 0, kRailWidthPx, 80}, 0, two)
              .dashes.empty());
    CHECK(!layoutMarkerRail(Rect{0, 0, kRailWidthPx, 86}, 0, two)
               .dashes.empty());
}

void testTwoCommandsAreOneCompactStack() {
    const Rect track{0, 0, kRailWidthPx, 400};
    const std::vector<RailCommand> commands = {{0, 0, true}, {100, 0, true}};
    const MarkerRailOverlay rail = layoutMarkerRail(track, 100, commands);

    CHECK(rail.visible());
    CHECK(rail.dashes.size() == 2);
    // Content height: 6 px inset + 10 px between the two row centres + 6 px.
    CHECK(rail.contentHeight == 22);
    CHECK(rail.frame.w == kRailWidthPx);
    CHECK(rail.frame.h == 22);
    CHECK(rail.frame.y == track.y + (track.h - 22) / 2);
    CHECK(rail.maxScrollPx == 0);
    CHECK(rail.scrollPx == 0);

    // The two rows sit 10 px apart, centred: the reference's two-tick stack,
    // instead of one at the top and one at the bottom of the track.
    CHECK(rail.dashes[0].rect.x == track.x);
    CHECK(rail.dashes[0].rect.w == kRailWidthPx);
    CHECK(rail.dashes[0].rect.h == kRailPitchPx);
    CHECK(rail.dashes[1].rect.y == rail.dashes[0].rect.y + kRailPitchPx);
    CHECK(rail.dashes[0].rect.y == rail.frame.y + 1);
    CHECK(rail.dashes[1].rect.y + rail.dashes[1].rect.h ==
          rail.frame.y + rail.frame.h - 1);
    CHECK(rail.dashes[0].index == 0 && rail.dashes[1].index == 1);
    CHECK(rail.dashes[0].anchorRow == 0 && rail.dashes[1].anchorRow == 100);
    // The viewport top at/after the second anchor makes it current.
    CHECK(!rail.dashes[0].current && rail.dashes[1].current);
    CHECK(rail.activeAnchorRow == 100);

    // Above every anchor the oldest row is the position marker.
    const MarkerRailOverlay above = layoutMarkerRail(track, -5, commands);
    CHECK(above.dashes[0].current && !above.dashes[1].current);
}

void testFixedPitchIgnoresRowSpread() {
    const Rect track{0, 0, kRailWidthPx, 400};
    // Wildly lopsided anchors keep the same fixed pitch: the ladder is an
    // index, not a row-proportional map.
    const std::vector<RailCommand> commands = {
        {0, 0, true}, {150, 0, true}, {9000, 0, true}};
    const MarkerRailOverlay rail = layoutMarkerRail(track, 9000, commands);
    CHECK(rail.dashes.size() == 3);
    for (std::size_t i = 0; i < rail.dashes.size(); ++i) {
        CHECK(rail.dashes[i].rect.y ==
              rail.dashes[0].rect.y + static_cast<int>(i) * kRailPitchPx);
        CHECK(rail.dashes[i].rect.h == kRailPitchPx);
        CHECK(rail.dashes[i].rect.w == kRailWidthPx);
    }
    CHECK(rail.contentHeight == 32);
    CHECK(rail.frame.h == 32);
    CHECK(rail.frame.y == track.y + (track.h - 32) / 2);
    CHECK(rail.dashes.back().current);
}

void testFailureAndRunningFlags() {
    const Rect track{0, 0, kRailWidthPx, 400};
    const std::vector<RailCommand> commands = {
        {50, 7, true}, {150, 0, true}, {250, 0, false}};
    const MarkerRailOverlay rail = layoutMarkerRail(track, 250, commands);
    CHECK(rail.dashes.size() == 3);
    CHECK(rail.dashes[0].done && rail.dashes[0].exitCode == 7);
    CHECK(rail.dashes[1].done && rail.dashes[1].exitCode == 0);
    CHECK(!rail.dashes[2].done);
    CHECK(rail.dashes[2].current);
    // The failure is a state, not a different row shape: the pitch stays
    // fixed so the ladder never grows a taller bar.
    for (const RailDash& dash : rail.dashes) {
        CHECK(dash.rect.h == kRailPitchPx);
    }
}

void testOverflowScrollsAndKeepsActiveCentred() {
    const Rect track{0, 0, kRailWidthPx, 400};
    std::vector<RailCommand> commands;
    for (int i = 0; i < 100; ++i) {
        commands.push_back({i * 10, i % 7 == 0 ? 1 : 0, i % 7 != 0});
    }
    const int currentIndex = 50;
    const MarkerRailOverlay rail =
        layoutMarkerRail(track, currentIndex * 10, commands);

    const int contentHeight = 2 * kRailInsetPx + 99 * kRailPitchPx;
    const int frameCap = std::min(kRailMaxFrameHeightPx,
                                  track.h - kRailFrameEndMarginPx);
    CHECK(rail.contentHeight == contentHeight);
    CHECK(rail.frame.h == frameCap);
    CHECK(rail.frame.y == track.y + (track.h - frameCap) / 2);
    CHECK(rail.maxScrollPx == contentHeight - frameCap);
    // The active row's centre is at the middle of the frame.
    const int activeCentre = kRailInsetPx + currentIndex * kRailPitchPx;
    CHECK(rail.scrollPx == activeCentre - frameCap / 2);
    CHECK(rail.activeAnchorRow == currentIndex * 10);
    CHECK(!rail.dashes.empty());
    CHECK(rail.dashes.front().index > 0);  // the window starts mid-list
    CHECK(rail.dashes.back().index < 99);

    int currentCount = 0;
    int previousY = rail.frame.y - 1;
    const int frameCentre = rail.frame.y + rail.frame.h / 2;
    for (const RailDash& dash : rail.dashes) {
        CHECK(dash.rect.y >= rail.frame.y);
        CHECK(dash.rect.y + dash.rect.h <= rail.frame.y + rail.frame.h);
        CHECK(dash.rect.y >= previousY);
        previousY = dash.rect.y;
        if (dash.current) {
            ++currentCount;
            CHECK(dash.index == currentIndex);
            const int centre = dash.rect.y + dash.rect.h / 2;
            CHECK(std::abs(centre - frameCentre) <= kRailPitchPx / 2 + 1);
        }
    }
    CHECK(currentCount == 1);

    // Manual scroll overrides the centring and clamps to the extents.
    const MarkerRailOverlay top = layoutMarkerRail(track, 500, commands, 0);
    CHECK(top.scrollPx == 0);
    CHECK(top.dashes.front().index == 0);
    const MarkerRailOverlay bottom =
        layoutMarkerRail(track, 500, commands, 1000000);
    CHECK(bottom.scrollPx == bottom.maxScrollPx);
    CHECK(bottom.dashes.back().index == 99);
    // The manual window need not contain the active row.
    int visibleCurrent = 0;
    for (const RailDash& dash : top.dashes) {
        visibleCurrent += dash.current ? 1 : 0;
    }
    CHECK(visibleCurrent == 0);
}

void testMarkStreamThroughPairingAndLayout() {
    // The whole App path: marks -> pairing -> layout. Every command reaches
    // a C; the trailing prompt does not (still running). The viewport top at
    // the live view makes the newest command the current one.
    const Rect track{0, 0, kRailWidthPx, 400};
    const std::vector<CommandMark> marks = {
        mark(0, MarkEvent::PromptStart),
        mark(1, MarkEvent::CommandStart),
        mark(3, MarkEvent::CommandDone, 1),    // failed, oldest
        mark(150, MarkEvent::PromptStart),
        mark(151, MarkEvent::CommandStart),
        mark(200, MarkEvent::CommandDone, 0),  // ok
        mark(260, MarkEvent::PromptStart),
        mark(261, MarkEvent::CommandStart),    // still running, live grid
    };
    const std::vector<RailCommand> commands = pairRailCommands(marks);
    const MarkerRailOverlay rail = layoutMarkerRail(track, 261, commands);
    CHECK(rail.dashes.size() == 3);
    CHECK(rail.contentHeight == 32);
    CHECK(rail.dashes[0].anchorRow == 0);
    CHECK(rail.dashes[0].done && rail.dashes[0].exitCode == 1);
    CHECK(rail.dashes[1].anchorRow == 150);
    CHECK(rail.dashes[1].done && rail.dashes[1].exitCode == 0);
    CHECK(rail.dashes[2].anchorRow == 260);
    CHECK(!rail.dashes[2].done);
    CHECK(!rail.dashes[0].current && !rail.dashes[1].current);
    CHECK(rail.dashes[2].current);
    CHECK(rail.dashes[0].rect.y + kRailPitchPx == rail.dashes[1].rect.y);
    CHECK(rail.dashes[1].rect.y + kRailPitchPx == rail.dashes[2].rect.y);
}

// ---------------------------------------------------------------------------
// The rail lane is its own column: left of the scrollbar, 2 px of gap.
// ---------------------------------------------------------------------------

void testRailRectIsOwnColumn() {
    const GridGeometry grid = GridGeometry::compute(900, 600, 8, 16, 8, 30);
    const Rect bar = grid.scrollbarRect();
    const Rect lane = grid.railRect(kRailWidthPx);

    // Immediately left of the scrollbar with 2 px of separation: two
    // columns, never one painted onto the other.
    CHECK(lane.w == kRailWidthPx);
    CHECK(lane.x + lane.w + 2 == bar.x);
    CHECK(lane.y == bar.y);
    CHECK(lane.h == bar.h);

    // Overlay invariant: compute() takes no rail input, so the column count
    // is the pure window/cell formula whether or not the lanes are drawn.
    CHECK(grid.cols == (900 - 2 * grid.padding) / grid.cellW);

    // A grid too narrow to fit both lanes keeps the scrollbar and drops the
    // lane instead of squeezing the content.
    const GridGeometry narrow = GridGeometry::compute(32, 600, 8, 16, 8, 30);
    CHECK(narrow.scrollbarRect().w > 0);
    CHECK(narrow.railRect(kRailWidthPx).w == 0);
}

void testRailHotZoneAndDashHit() {
    const Rect track{78, 40, kRailWidthPx, 400};
    const std::vector<RailCommand> commands = {
        RailCommand{0, 0, true}, RailCommand{50, 0, true},
        RailCommand{100, 0, false}};
    MarkerRailOverlay rail = layoutMarkerRail(track, 100, commands);
    CHECK(rail.dashes.size() == 3);
    // The live-view viewport top makes the newest command current.
    CHECK(rail.dashes[2].current);

    // The hot zone is the centred ladder frame plus the slop into the last
    // grid column; the track above and below the frame stays terminal.
    const Rect hot = railHotZone(rail);
    CHECK(hot.x == rail.frame.x - kRailHotSlopPx);
    CHECK(hot.w == rail.frame.w + kRailHotSlopPx);
    CHECK(hot.y == rail.frame.y);
    CHECK(hot.h == rail.frame.h);
    // App's cheap geometry guard still wraps the full track column.
    const Rect guard = railHotZone(rail.track);
    CHECK(guard.h == track.h);
    CHECK(guard.y == track.y);
    CHECK(guard != hot);

    // Each row is a 10 px hit target: the whole row hits, not just the 2 px
    // mark, and rows tile the frame at a fixed pitch.
    for (std::size_t i = 0; i < rail.dashes.size(); ++i) {
        const Rect& r = rail.dashes[i].rect;
        CHECK(railDashAt(rail, track.x, r.y) == static_cast<int>(i));
        CHECK(railDashAt(rail, track.x, r.y + r.h - 1) ==
              static_cast<int>(i));
        CHECK(railDashAt(rail, hot.x, r.y + 5) == static_cast<int>(i));
        CHECK(railDashAt(rail, hot.x + hot.w - 1, r.y + 5) ==
              static_cast<int>(i));
    }
    // Outside the frame (above/below) or outside the hot slop never hits.
    CHECK(railDashAt(rail, track.x, rail.frame.y - 1) == -1);
    CHECK(railDashAt(rail, track.x, rail.frame.y + rail.frame.h) == -1);
    CHECK(railDashAt(rail, hot.x - 1, rail.frame.y + 5) == -1);
    CHECK(railDashAt(rail, hot.x + hot.w, rail.frame.y + 5) == -1);

    // An overlay without dashes has nothing to hit.
    MarkerRailOverlay empty;
    empty.track = track;
    CHECK(!empty.visible());
    CHECK(railDashAt(empty, track.x, rail.frame.y + 5) == -1);
}

void testRailJumpOffsetClamps() {
    MarkerRailOverlay rail;
    rail.track = Rect{8, 40, 8, 400};
    rail.historyLines = 100;
    // The settled formula: offset = clamp(history - anchor, 0, history) puts
    // the anchor row at the viewport top. First anchor -> full depth, an
    // anchor past the history end (live prompt) -> the live view.
    CHECK(railJumpOffset(rail, 0) == 100);
    CHECK(railJumpOffset(rail, 1) == 99);
    CHECK(railJumpOffset(rail, 50) == 50);
    CHECK(railJumpOffset(rail, 100) == 0);
    CHECK(railJumpOffset(rail, 150) == 0);
    // Degenerate depth still lands on the live view without undefined
    // clamp ranges.
    rail.historyLines = 0;
    CHECK(railJumpOffset(rail, 0) == 0);
    rail.historyLines = 100;
    // An empty track changes nothing about the offset math.
    rail.track = Rect{};
    CHECK(railJumpOffset(rail, 40) == 60);
}

// ---------------------------------------------------------------------------
// Hover tooltip: status line, command-text folding, panel placement.
// ---------------------------------------------------------------------------

void testRailStatusText() {
    // A finished command carries the spec's status line: the localized
    // success word (✓ 成功, English "✓ ok") and the bare "✗ exit N" on
    // failure. A command without its D yet gets no status line at all, so
    // there is deliberately no spelling for it -- the caller omits the line.
    CHECK(railStatusText(0, UiLanguage::English) == "\xE2\x9C\x93 ok");  // ✓ ok
    CHECK(railStatusText(0, UiLanguage::Chinese) ==
          "\xE2\x9C\x93 \xE6\x88\x90\xE5\x8A\x9F");  // ✓ 成功
    CHECK(railStatusText(1, UiLanguage::English) == "\xE2\x9C\x97 exit 1");
    CHECK(railStatusText(42, UiLanguage::Chinese) == "\xE2\x9C\x97 exit 42");
}

void testFoldShortText() {
    // Empty input folds to nothing: the tooltip then shows the status alone.
    CHECK(foldCommandText("", 60, 3).empty());
    const std::vector<std::string> one = foldCommandText("cargo test", 60, 3);
    CHECK(one.size() == 1);
    CHECK(one[0] == "cargo test");
    // Line tails never keep blank padding.
    const std::vector<std::string> spaced = foldCommandText("hi  ", 60, 3);
    CHECK(spaced.size() == 1);
    CHECK(spaced[0] == "hi");
    // Trailing newlines carry no content.
    CHECK(foldCommandText("hi\n", 60, 3).size() == 1);
    CHECK(foldCommandText("\n\n", 60, 3).empty());
}

void testFoldWrapsAtCellWidth() {
    // Widths are grid cells (codepointCellWidth), the unit tabTextWidth and
    // the label painters measure in.
    const std::vector<std::string> wrapped =
        foldCommandText("aaa bbb ccc", 7, 5);
    CHECK(wrapped.size() == 2);
    CHECK(wrapped[0] == "aaa bbb");
    CHECK(wrapped[1] == "ccc");
    // A wrap point drops the spaces it folds over.
    const std::vector<std::string> spaced = foldCommandText("aaaa bb ", 4, 5);
    CHECK(spaced.size() == 2);
    CHECK(spaced[0] == "aaaa");
    CHECK(spaced[1] == "bb");
    // One long word overflows a too-narrow line rather than splitting
    // mid-cluster; the painter's right limit still clips it.
    const std::vector<std::string> word = foldCommandText("abcdefgh", 3, 5);
    CHECK(word.size() == 3);
    CHECK(word[0] == "abc");
    CHECK(word[1] == "def");
    CHECK(word[2] == "gh");
}

void testFoldWideChars() {
    // A wide codepoint costs two cells: 你好世界 is 8 cells, so maxCols 5
    // wraps after 你好.
    const std::string wideText =
        "\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C";
    const std::vector<std::string> wrapped = foldCommandText(wideText, 5, 5);
    CHECK(wrapped.size() == 2);
    CHECK(wrapped[0] == "\xE4\xBD\xA0\xE5\xA5\xBD");
    CHECK(wrapped[1] == "\xE4\xB8\x96\xE7\x95\x8C");
}

void testFoldKeepsCombiningClustersTogether() {
    // e + U+0301 is one grapheme: it never splits across a line break and
    // costs its base's one cell.
    const std::string acute = "e\xCC\x81";
    const std::vector<std::string> folded = foldCommandText(acute + "x", 1, 5);
    CHECK(folded.size() == 2);
    CHECK(folded[0] == acute);
    CHECK(folded[1] == "x");
}

void testFoldNewlines() {
    // '\n' forces a break; interior empty lines are kept.
    const std::vector<std::string> multi =
        foldCommandText("echo a\necho b", 60, 5);
    CHECK(multi.size() == 2);
    CHECK(multi[0] == "echo a");
    CHECK(multi[1] == "echo b");
    const std::vector<std::string> gap = foldCommandText("a\n\nb", 60, 5);
    CHECK(gap.size() == 3);
    CHECK(gap[0] == "a" && gap[1].empty() && gap[2] == "b");
}

void testFoldEllipsizesTail() {
    // More content than three lines of 10 cells: the third line keeps as
    // many cells as fit before a one-cell ellipsis.
    const std::vector<std::string> folded =
        foldCommandText("0123456789abcdefghij01234567890", 10, 3);
    CHECK(folded.size() == 3);
    CHECK(folded[0] == "0123456789");
    CHECK(folded[1] == "abcdefghij");
    CHECK(folded[2] == "012345678\xE2\x80\xA6");
    // Exactly three lines fit without an ellipsis.
    const std::vector<std::string> exact =
        foldCommandText("0123456789abcdefghij0123456789", 10, 3);
    CHECK(exact.size() == 3);
    CHECK(exact[2] == "0123456789");
    // The ellipsis also replaces content beyond a newline in the tail.
    const std::vector<std::string> broken =
        foldCommandText("aaaa\nbbbb\ncccc\ndddd", 10, 3);
    CHECK(broken.size() == 3);
    CHECK(broken[2] == "cccc\xE2\x80\xA6");
    // A degenerate one-cell fold still ends in the ellipsis alone.
    const std::vector<std::string> narrow = foldCommandText("abcdef", 1, 2);
    CHECK(narrow.size() == 2);
    CHECK(narrow[1] == "\xE2\x80\xA6");
}

void testRailTooltipCommandLine() {
    // Blank input folds to nothing: a status-only card gets no bare marker.
    CHECK(railTooltipCommandLine("").empty());
    CHECK(railTooltipCommandLine("   ").empty());
    // The command line wears the prompt marker; ordinary commands fit whole.
    CHECK(railTooltipCommandLine("ll") == "~ ll");
    CHECK(railTooltipCommandLine("cargo test --all") ==
          "~ cargo test --all");
    // The marker counts against the 60-cell budget: 58 cells of command fit
    // after it without an ellipsis.
    const std::string exact(58, 'a');
    CHECK(railTooltipCommandLine(exact) == "~ " + exact);
    // One more cell overflows and ellipsizes the command, never the marker.
    const std::string longCommand(59, 'a');
    CHECK(railTooltipCommandLine(longCommand) ==
          "~ " + std::string(57, 'a') + "\xE2\x80\xA6");
    // Multi-line input folds to the single command line budget.
    CHECK(railTooltipCommandLine("echo a\necho b") ==
          "~ echo a\xE2\x80\xA6");
}

void testRailTooltipLineClassification() {
    RailTooltip tooltip;
    tooltip.lines = {"~ ll", "out 1", "out 2", "\xE2\x9C\x93 ok"};
    tooltip.outputBegin = 1;
    tooltip.outputEnd = 3;
    tooltip.statusIndex = 3;
    CHECK(!railTooltipLineIsOutput(tooltip, -1));
    CHECK(!railTooltipLineIsOutput(tooltip, 0));
    CHECK(railTooltipLineIsOutput(tooltip, 1));
    CHECK(railTooltipLineIsOutput(tooltip, 2));
    CHECK(!railTooltipLineIsOutput(tooltip, 3));
    CHECK(!railTooltipLineIsOutput(tooltip, 4));

    // No command text: output starts at line 0; no output: nothing is output.
    RailTooltip outputOnly;
    outputOnly.lines = {"out 1", "out 2"};
    outputOnly.outputBegin = 0;
    outputOnly.outputEnd = 2;
    CHECK(railTooltipLineIsOutput(outputOnly, 0));
    CHECK(railTooltipLineIsOutput(outputOnly, 1));
    RailTooltip statusOnly = outputOnly;
    statusOnly.lines = {"\xE2\x9C\x93 ok"};
    statusOnly.outputBegin = 0;
    statusOnly.outputEnd = 0;
    statusOnly.statusIndex = 0;
    CHECK(!railTooltipLineIsOutput(statusOnly, 0));
}

void testTailCommandLines() {
    CHECK(tailCommandLines("", 3).empty());
    CHECK(tailCommandLines("one\ntwo\nthree\nfour", 3) ==
          "two\nthree\nfour");
    // Empty and all-blank logical lines are separation, not budget: the last
    // three non-empty lines win.
    CHECK(tailCommandLines("a\n\nb\n \nc\n\n", 2) == "b\nc");
    // Fewer lines than the budget keeps everything.
    CHECK(tailCommandLines("only", 3) == "only");
    CHECK(tailCommandLines("a\nb", 0).empty());
}

void testRailTooltipRectPlacement() {
    const Rect dash{200, 100, kRailWidthPx, kRailPitchPx};
    // Default: left of the lane, vertically centred on the row. The right
    // edge stops kRailTooltipGapPx short of the rail so the card never
    // covers the marks.
    const Rect centred = railTooltipRect(dash, 120, 60, 800, 600);
    CHECK(centred.x == dash.x - kRailTooltipGapPx - 120);
    CHECK(centred.x + centred.w == dash.x - kRailTooltipGapPx);
    CHECK(centred.y == dash.y + dash.h / 2 - 60 / 2);
    CHECK(centred.w == 120 && centred.h == 60);

    // Near the bottom edge the panel flips above the anchor instead of
    // crossing the window.
    const Rect low{200, 570, kRailWidthPx, kRailPitchPx};
    const Rect flipped = railTooltipRect(low, 120, 60, 800, 600);
    CHECK(flipped.y == 575 - 60 - kRailTooltipGapPx);
    CHECK(flipped.y + flipped.h <= 600);

    // Near the top edge centring would go negative: clamp to the top.
    const Rect high{200, 4, kRailWidthPx, kRailPitchPx};
    const Rect clamped = railTooltipRect(high, 120, 60, 800, 600);
    CHECK(clamped.y == 0);

    // A panel wider than the space to the left pins to the origin instead of
    // drawing negative coordinates; the painter clips the overflow.
    const Rect pinned =
        railTooltipRect(Rect{60, 100, kRailWidthPx, kRailPitchPx}, 120, 60,
                        800, 600);
    CHECK(pinned.x == 0);

    // Degenerate windows and panels are invisible.
    CHECK(railTooltipRect(dash, 120, 60, 0, 600) == Rect{});
    CHECK(railTooltipRect(dash, 120, 60, 800, -1) == Rect{});
    CHECK(railTooltipRect(dash, 0, 60, 800, 600) == Rect{});
    CHECK(railTooltipRect(dash, 120, 0, 800, 600) == Rect{});
}

// Per-frame rebuilds reuse the command vector and dash vector capacity instead
// of allocating fresh containers for every animation frame.
void testReuseStorage() {
    const std::vector<CommandMark> marks = {
        mark(5, MarkEvent::PromptStart),   mark(7, MarkEvent::CommandStart),
        mark(9, MarkEvent::CommandDone),   mark(12, MarkEvent::PromptStart),
        mark(14, MarkEvent::CommandStart), mark(20, MarkEvent::CommandDone, 3),
    };
    std::vector<RailCommand> commands;
    pairRailCommandsInto(marks, commands);
    CHECK(commands.size() == 2);
    const RailCommand* commandData = commands.data();
    const size_t commandCapacity = commands.capacity();
    pairRailCommandsInto(marks, commands);
    CHECK(commands.size() == 2);
    CHECK(commands.data() == commandData);
    CHECK(commands.capacity() == commandCapacity);

    const Rect track{0, 0, kRailWidthPx, 200};
    MarkerRailOverlay rail;
    layoutMarkerRailInto(rail, track, 14, commands);
    CHECK(!rail.dashes.empty());
    const RailDash* dashData = rail.dashes.data();
    const size_t dashCapacity = rail.dashes.capacity();
    layoutMarkerRailInto(rail, track, 14, commands);
    CHECK(rail.dashes.data() == dashData);
    CHECK(rail.dashes.capacity() == dashCapacity);

    // Clearing for a hidden rail keeps the dash storage too.
    layoutMarkerRailInto(rail, Rect{}, 0, {});
    CHECK(rail.dashes.empty());
    CHECK(rail.dashes.capacity() == dashCapacity);
}

}  // namespace

int main() {
    testPairingAdjacentCommands();
    testPairingIgnoresMarksBeforeFirstPrompt();
    testPairingUnterminatedLastCommand();
    testPairingFirstDoneWins();
    testPairingAdjacentPromptsAndEmpty();
    testPairingDoubleEmitterStream();
    testVisibilityCombinations();
    testRailDashWidth();
    testRailHoverAnimation();
    testLayoutDegenerate();
    testTwoCommandsAreOneCompactStack();
    testFixedPitchIgnoresRowSpread();
    testFailureAndRunningFlags();
    testOverflowScrollsAndKeepsActiveCentred();
    testMarkStreamThroughPairingAndLayout();
    testRailRectIsOwnColumn();
    testRailHotZoneAndDashHit();
    testRailJumpOffsetClamps();
    testRailStatusText();
    testFoldShortText();
    testFoldWrapsAtCellWidth();
    testFoldWideChars();
    testFoldKeepsCombiningClustersTogether();
    testFoldNewlines();
    testFoldEllipsizesTail();
    testRailTooltipCommandLine();
    testRailTooltipLineClassification();
    testTailCommandLines();
    testRailTooltipRectPlacement();
    testReuseStorage();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all rail tests passed\n");
    return EXIT_SUCCESS;
}
