// IME/text-input state machine: Stop+Start context reset, candidate area
// resend, stale queued text-event filtering, preedit/commit/search routing and
// the one-time start-failure warning. SDL calls are injected.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "app/AppInput.h"
#include "app/TextInput.h"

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

struct FakeTextInput {
    bool active = false;
    bool failStart = false;
    int startCalls = 0;
    int stopCalls = 0;
    int areaCalls = 0;
    int warnings = 0;
    std::string warning;
    std::string failureText = "raw SDL error";
    std::vector<std::string> ops;
    std::vector<std::optional<TextInputRect>> areas;

    TextInputState::Backend backend() {
        TextInputState::Backend b;
        b.isActive = [this] { return active; };
        b.start = [this] {
            ++startCalls;
            ops.push_back("start");
            if (failStart) return false;
            active = true;
            return true;
        };
        b.stop = [this] {
            ++stopCalls;
            ops.push_back("stop");
            active = false;
            return true;
        };
        b.setArea = [this](const TextInputRect* rect) {
            ++areaCalls;
            if (rect) {
                areas.emplace_back(*rect);
            } else {
                areas.emplace_back(std::nullopt);
            }
        };
        b.warn = [this](std::string_view message) {
            ++warnings;
            warning.assign(message);
        };
        b.failureMessage = [this] { return failureText; };
        return b;
    }
};

constexpr TextInputRect kCursorA{10, 20, 8, 16};
constexpr TextInputRect kCursorB{40, 20, 8, 16};

void testFailureMessage() {
    const std::string wayland =
        textInputFailureMessage(true, "no text-input-v3");
    CHECK(wayland.find("no text-input-v3") != std::string::npos);
    CHECK(wayland.find("zwp_text_input_v3") != std::string::npos);
    CHECK(wayland.find("POPTERM_XWAYLAND=1") != std::string::npos);
    CHECK(wayland.find("X11/XIM") != std::string::npos);

    const std::string other = textInputFailureMessage(false, "boom");
    CHECK(other.find("boom") != std::string::npos);
    CHECK(other.find("POPTERM_XWAYLAND=1") == std::string::npos);
}

void testSyncStartsAndStopsOnlyWhenNeeded() {
    FakeTextInput fake;
    TextInputState state(fake.backend());

    state.sync(false);
    CHECK(fake.startCalls == 0);
    CHECK(fake.stopCalls == 0);

    state.sync(true);
    CHECK(fake.active);
    CHECK(fake.startCalls == 1);
    CHECK(fake.stopCalls == 0);

    // Already active: no redundant SDL_StartTextInput call.
    state.sync(true);
    CHECK(fake.startCalls == 1);

    state.sync(false);
    CHECK(!fake.active);
    CHECK(fake.stopCalls == 1);

    // Already inactive: no redundant stop.
    state.sync(false);
    CHECK(fake.stopCalls == 1);
}

void testResetContextTogglesStopStartAndResendsArea() {
    FakeTextInput fake;
    TextInputState state(fake.backend());
    state.sync(true);
    CHECK(fake.active);
    fake.ops.clear();

    CHECK(state.setPreedit("にほ"));
    state.updateArea(&kCursorA);
    CHECK(fake.areaCalls == 1);
    CHECK(fake.areas.back() == std::optional<TextInputRect>(kCursorA));

    // Pane/tab/search switch: stop+start must actually toggle, preedit is
    // cleared, and the same cursor rect is sent again for the new context.
    state.resetContext(true, 1000);
    CHECK(fake.ops.size() == 2);
    CHECK(fake.ops[0] == "stop");
    CHECK(fake.ops[1] == "start");
    CHECK(fake.stopCalls == 1);
    CHECK(fake.startCalls == 2);
    CHECK(fake.active);
    CHECK(!state.preeditActive());
    CHECK(state.preedit().empty());
    // The old area was cleared and the cache invalidated.
    CHECK(fake.areaCalls == 2);
    CHECK(!fake.areas.back().has_value());
    state.updateArea(&kCursorA);
    CHECK(fake.areaCalls == 3);
    CHECK(fake.areas.back() == std::optional<TextInputRect>(kCursorA));
    state.updateArea(&kCursorA);
    CHECK(fake.areaCalls == 3);

    // Context switch into a hidden/unfocused state stops without restarting.
    state.resetContext(false, 2000);
    CHECK(!fake.active);
    CHECK(fake.stopCalls == 2);
    CHECK(fake.startCalls == 2);
    CHECK(fake.areaCalls == 4);
    CHECK(!fake.areas.back().has_value());
}

void testResetContextWhenInactive() {
    FakeTextInput fake;
    TextInputState state(fake.backend());

    // Not active and target context is active: start only (no stray stop).
    state.resetContext(true, 100);
    CHECK(fake.stopCalls == 0);
    CHECK(fake.startCalls == 1);
    CHECK(fake.active);

    FakeTextInput idle;
    TextInputState idleState(idle.backend());
    idleState.resetContext(false, 100);
    CHECK(idle.startCalls == 0);
    CHECK(idle.stopCalls == 0);
    CHECK(!idle.active);
}

void testAreaCacheInvalidation() {
    FakeTextInput fake;
    TextInputState state(fake.backend());

    state.updateArea(&kCursorA);
    CHECK(fake.areaCalls == 1);
    state.updateArea(&kCursorA);
    CHECK(fake.areaCalls == 1);
    state.updateArea(&kCursorB);
    CHECK(fake.areaCalls == 2);
    CHECK(fake.areas.back() == std::optional<TextInputRect>(kCursorB));

    state.updateArea(nullptr);
    CHECK(fake.areaCalls == 3);
    CHECK(!fake.areas.back().has_value());
    state.updateArea(nullptr);
    CHECK(fake.areaCalls == 3);

    // A layout change invalidates the cache and resends even the same rect.
    state.updateArea(&kCursorA);
    CHECK(fake.areaCalls == 4);
    state.invalidateArea();
    state.updateArea(&kCursorA);
    CHECK(fake.areaCalls == 5);

    // A reset clears the native area and the next show resends it.
    state.resetContext(false, 500);
    CHECK(fake.areaCalls == 6);
    CHECK(!fake.areas.back().has_value());
    state.updateArea(&kCursorA);
    CHECK(fake.areaCalls == 7);
    CHECK(fake.areas.back() == std::optional<TextInputRect>(kCursorA));
}

void testStaleTextEventBarrier() {
    FakeTextInput fake;
    TextInputState state(fake.backend());

    // No reset yet: every queued event belongs to the current context.
    CHECK(state.acceptsTextEvent(0));
    CHECK(state.acceptsTextEvent(50));

    state.resetContext(false, 1000);
    CHECK(!state.acceptsTextEvent(999));
    CHECK(!state.acceptsTextEvent(1000));
    CHECK(state.acceptsTextEvent(1001));

    state.resetContext(false, 2000);
    CHECK(!state.acceptsTextEvent(1500));
    CHECK(!state.acceptsTextEvent(2000));
    CHECK(state.acceptsTextEvent(2001));

    // A later reset cannot lower the barrier (older queued events stay stale).
    state.resetContext(false, 1500);
    CHECK(!state.acceptsTextEvent(1800));
    CHECK(state.acceptsTextEvent(2001));
}

void testPreeditCommitAndSearchRouting() {
    FakeTextInput fake;
    TextInputState state(fake.backend());

    CHECK(state.setPreedit("か"));
    CHECK(state.preeditActive());
    CHECK(state.preedit() == "か");
    CHECK(state.setPreedit("かな"));
    CHECK(!state.setPreedit("かな"));
    CHECK(state.preedit() == "かな");

    // Commit flow: capture that a preedit was active, then clear it. An IME
    // commit is never swallowed by a pending binding chord.
    const bool imeCommit = state.preeditActive();
    state.clearPreedit();
    CHECK(imeCommit);
    CHECK(!state.preeditActive());
    CHECK(state.preedit().empty());
    CHECK(!textInputConsumedByBinding(false, imeCommit, 1));
    CHECK(textInputConsumedByBinding(false, false, 1));

    // Search owns committed text too and must not swallow it either.
    CHECK(!textInputConsumedByBinding(true, false, 1));

    // Terminal preedit and stale events cannot leak into a newly opened search
    // context: reset clears preedit and rejects events timestamped before it.
    CHECK(state.setPreedit("old"));
    state.resetContext(true, 3000);
    CHECK(!state.preeditActive());
    CHECK(!state.acceptsTextEvent(2999));
    CHECK(state.acceptsTextEvent(3001));
    CHECK(state.setPreedit("search"));
    CHECK(state.preedit() == "search");
}

void testContextTransitionsAcrossUiStates() {
    FakeTextInput fake;
    TextInputState state(fake.backend());

    // Visible + focused terminal starts input.
    state.sync(true);
    CHECK(fake.startCalls == 1);
    fake.ops.clear();

    // Pane or tab switch while still focused: stop+start toggle.
    state.resetContext(true, 100);
    CHECK(fake.ops == std::vector<std::string>({"stop", "start"}));

    // Opening and closing search each rebuild the input context.
    fake.ops.clear();
    state.resetContext(true, 200);
    state.resetContext(true, 300);
    CHECK(fake.ops == std::vector<std::string>({"stop", "start", "stop",
                                                "start"}));
    CHECK(fake.active);

    // Hiding the popup stops without restarting; the hidden loop keeps it off.
    fake.ops.clear();
    state.resetContext(false, 400);
    CHECK(fake.ops == std::vector<std::string>({"stop"}));
    state.sync(false);
    CHECK(fake.ops == std::vector<std::string>({"stop"}));

    // Focus lost while visible: stop and arm barrier, no restart.
    state.sync(true);  // simulate focus regained and visible again
    CHECK(fake.active);
    fake.ops.clear();
    state.resetContext(false, 500);
    CHECK(fake.ops == std::vector<std::string>({"stop"}));
    CHECK(!state.acceptsTextEvent(450));

    // Settings open while focus-loss event is still pending: stop again if
    // needed, and stale settings text events stay blocked. Close + focus gain
    // starts a fresh context.
    state.resetContext(false, 600);
    CHECK(!state.acceptsTextEvent(550));
    state.sync(true);
    CHECK(fake.active);
    CHECK(fake.startCalls > 0);
}

void testOneTimeStartFailureWarning() {
    FakeTextInput fake;
    fake.failStart = true;
    fake.failureText =
        textInputFailureMessage(true, "Wayland text input unavailable");
    TextInputState state(fake.backend());

    state.sync(true);
    CHECK(fake.startCalls == 1);
    CHECK(fake.warnings == 1);
    CHECK(fake.warning.find("zwp_text_input_v3") != std::string::npos);
    CHECK(fake.warning.find("POPTERM_XWAYLAND=1") != std::string::npos);
    CHECK(!fake.active);
    CHECK(state.warnedStartFailure());

    // Repeated focus/context transitions neither retry the doomed SDL call
    // nor log the warning again.
    state.sync(true);
    CHECK(fake.startCalls == 1);
    CHECK(fake.warnings == 1);
    state.resetContext(false, 100);
    state.resetContext(true, 200);
    CHECK(fake.startCalls == 1);
    CHECK(fake.warnings == 1);

    // A successful session that fails later also warns once and latches.
    FakeTextInput ok;
    TextInputState okState(ok.backend());
    okState.sync(true);
    CHECK(ok.startCalls == 1);
    CHECK(ok.warnings == 0);
    CHECK(ok.active);
    okState.sync(false);
    ok.failStart = true;
    okState.sync(true);
    CHECK(ok.startCalls == 2);
    CHECK(ok.warnings == 1);
    okState.sync(false);
    okState.sync(true);
    CHECK(ok.startCalls == 2);
    CHECK(ok.warnings == 1);
}

}  // namespace

int main() {
    testFailureMessage();
    testSyncStartsAndStopsOnlyWhenNeeded();
    testResetContextTogglesStopStartAndResendsArea();
    testResetContextWhenInactive();
    testAreaCacheInvalidation();
    testStaleTextEventBarrier();
    testPreeditCommitAndSearchRouting();
    testContextTransitionsAcrossUiStates();
    testOneTimeStartFailureWarning();

    if (gFailures) {
        std::fprintf(stderr, "%d text-input test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all text-input tests passed\n");
    return EXIT_SUCCESS;
}
