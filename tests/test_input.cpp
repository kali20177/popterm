// InputRouter: one pointer event has exactly one owner (strip, menu, drag or
// terminal), key repeats are swallowed, and click counting is stable. No SDL
// window is created; SDL is used only for its keycode/modifier constants.
#include <SDL3/SDL_keycode.h>

#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

#include "app/AppInput.h"
#include "app/InputRouter.h"
#include "app/MenuSpec.h"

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

bool has(const InputActions& actions, InputActionType type) {
    for (const InputAction& action : actions) {
        if (action.type == type) return true;
    }
    return false;
}

const InputAction* find(const InputActions& actions, InputActionType type) {
    for (const InputAction& action : actions) {
        if (action.type == type) return &action;
    }
    return nullptr;
}

std::vector<TabInfo> makeTabs(int count) {
    std::vector<TabInfo> tabs;
    for (int i = 0; i < count; ++i) {
        TabInfo info;
        info.id = i + 1;
        info.title = "Shell " + std::to_string(i + 1);
        info.active = i == 0;
        tabs.push_back(std::move(info));
    }
    return tabs;
}

TabBarOverlay makeBar(int windowW, int hoveredTab = 0, int hoveredClose = 0,
                      int count = 2) {
    return layoutTabBar(windowW, 30, 8, 18, makeTabs(count), hoveredTab,
                        hoveredClose, false, false);
}

PointerScene makeScene(const TabBarOverlay& bar, bool hasTabs = true,
                       bool windowVisible = true) {
    PointerScene scene;
    scene.tabBar = &bar;
    scene.menu = MenuMetrics{8, 18, 48, 900, 600};
    scene.hasTabs = hasTabs;
    scene.windowVisible = windowVisible;
    return scene;
}

PointerButtonInput pressAt(float x, float y, int button = kMouseLeft,
                           uint64_t timeMs = 0) {
    PointerButtonInput in;
    in.x = x;
    in.y = y;
    in.button = button;
    in.down = true;
    in.timeMs = timeMs;
    return in;
}

PointerButtonInput releaseAt(float x, float y, int button = kMouseLeft) {
    PointerButtonInput in;
    in.x = x;
    in.y = y;
    in.button = button;
    in.down = false;
    return in;
}

PointerMove moveTo(float x, float y, int cellX = 0, int cellY = 0) {
    PointerMove in;
    in.x = x;
    in.y = y;
    in.cellX = cellX;
    in.cellY = cellY;
    return in;
}

void testWindowBindings() {
    InputBindings bindings;
    bindings.toggleZoom =
        HotkeySpec{"super+ctrl+m", SDLK_M, kModSuper | kModCtrl};
    bindings.minimizeWindow = HotkeySpec{"super+m", SDLK_M, kModSuper};
    bindings.hideWindow = HotkeySpec{"super+h", SDLK_H, kModSuper};
    bindings.quitApp = HotkeySpec{"super+q", SDLK_Q, kModSuper};
    InputRouter router;

    auto press = [&](SDL_Keycode key, SDL_Keymod mods, bool repeat = false) {
        KeyInput in;
        in.key = key;
        in.mods = mods;
        in.repeat = repeat;
        return router.keyDown(in, bindings, 3);
    };

    InputActions actions = press(SDLK_M, SDL_KMOD_GUI | SDL_KMOD_CTRL);
    CHECK(has(actions, InputActionType::ToggleWindowZoom));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // Auto-repeat is swallowed but must not zoom again.
    actions = press(SDLK_M, SDL_KMOD_GUI | SDL_KMOD_CTRL, true);
    CHECK(!has(actions, InputActionType::ToggleWindowZoom));
    CHECK(has(actions, InputActionType::Consume));

    // Minimize and hide are separate bindings with the same hide action.
    actions = press(SDLK_M, SDL_KMOD_GUI);
    CHECK(has(actions, InputActionType::HideWindow));
    actions = press(SDLK_H, SDL_KMOD_GUI);
    CHECK(has(actions, InputActionType::HideWindow));

    actions = press(SDLK_Q, SDL_KMOD_GUI);
    CHECK(has(actions, InputActionType::QuitApp));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // An empty binding (Linux hide_window default) must not match anything.
    bindings.hideWindow = HotkeySpec{};
    actions = press(SDLK_H, SDL_KMOD_GUI);
    CHECK(!has(actions, InputActionType::HideWindow));
    CHECK(has(actions, InputActionType::ForwardKey));
}

void testKeyRepeatAndFallthrough() {
    InputBindings bindings;
    bindings.newTab = HotkeySpec{"super+t", SDLK_T, kModSuper};
    bindings.copy = HotkeySpec{"super+c", SDLK_C, kModSuper};
    InputRouter router;

    KeyInput key;
    key.key = SDLK_T;
    key.mods = SDL_KMOD_GUI;

    InputActions actions = router.keyDown(key, bindings, 3);
    CHECK(has(actions, InputActionType::NewTab));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));
    CHECK(actions.size() == 2u);  // Consume + the action

    // Auto-repeat is swallowed but must not fire the action again, and it
    // must not leak the chord (Ctrl-Tab etc.) into the terminal.
    key.repeat = true;
    actions = router.keyDown(key, bindings, 3);
    CHECK(!has(actions, InputActionType::NewTab));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));
    CHECK(actions.size() == 1u);  // swallow only

    // The same edge-trigger contract holds for later bindings in the router's
    // match order, not just the first one.
    key.key = SDLK_C;
    key.repeat = false;
    actions = router.keyDown(key, bindings, 3);
    CHECK(has(actions, InputActionType::Copy));
    CHECK(has(actions, InputActionType::Consume));
    key.repeat = true;
    actions = router.keyDown(key, bindings, 3);
    CHECK(!has(actions, InputActionType::Copy));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));
    CHECK(actions.size() == 1u);

    // An unbound key keeps its normal terminal press and repeat.
    KeyInput plain;
    plain.key = SDLK_X;
    actions = router.keyDown(plain, bindings, 3);
    CHECK(has(actions, InputActionType::ForwardKey));
    CHECK(!has(actions, InputActionType::Consume));
    CHECK(actions.size() == 1u);
    plain.repeat = true;
    actions = router.keyDown(plain, bindings, 3);
    CHECK(has(actions, InputActionType::ForwardKey));
    CHECK(!has(actions, InputActionType::Consume));

    // No live session: settings/new-tab still fire, terminal bindings do not.
    key.key = SDLK_T;
    key.repeat = false;
    actions = router.keyDown(key, bindings, 0);
    CHECK(has(actions, InputActionType::NewTab));
    key.key = SDLK_C;
    actions = router.keyDown(key, bindings, 0);
    CHECK(!has(actions, InputActionType::Copy));
    CHECK(!has(actions, InputActionType::ForwardKey));
}

void testModifierKeysAreNotTerminalInput() {
    InputBindings bindings;
    bindings.copy = HotkeySpec{"super+c", SDLK_C, kModSuper};
    InputRouter router;

    // SDL reports a modifier press as a KEY_DOWN. Forwarding it would scroll
    // to the live screen and clear the selection, so Cmd+C would lose the
    // range between the Cmd press and the c press. No action at all is right.
    const struct {
        uint32_t key;
        uint16_t mods;
    } modifiers[] = {
        {SDLK_LSHIFT, SDL_KMOD_LSHIFT}, {SDLK_RSHIFT, SDL_KMOD_RSHIFT},
        {SDLK_LCTRL, SDL_KMOD_LCTRL},   {SDLK_RCTRL, SDL_KMOD_RCTRL},
        {SDLK_LALT, SDL_KMOD_LALT},     {SDLK_RALT, SDL_KMOD_RALT},
        {SDLK_LGUI, SDL_KMOD_LGUI},     {SDLK_RGUI, SDL_KMOD_RGUI},
    };
    for (const auto& modifier : modifiers) {
        KeyInput in;
        in.key = modifier.key;
        in.mods = modifier.mods;
        const InputActions actions = router.keyDown(in, bindings, 3);
        CHECK(actions.empty());
    }

    // The chord itself still copies, including the auto-repeat swallow.
    KeyInput chord;
    chord.key = SDLK_C;
    chord.mods = SDL_KMOD_GUI;
    InputActions actions = router.keyDown(chord, bindings, 3);
    CHECK(has(actions, InputActionType::Copy));
    CHECK(has(actions, InputActionType::Consume));
    chord.repeat = true;
    actions = router.keyDown(chord, bindings, 3);
    CHECK(!has(actions, InputActionType::Copy));
    CHECK(has(actions, InputActionType::Consume));
}

void testPaneBindings() {
    InputBindings bindings;
    bindings.splitVertical =
        HotkeySpec{"alt+shift+equal", SDLK_EQUALS, kModAlt | kModShift};
    bindings.splitHorizontal =
        HotkeySpec{"alt+shift+minus", SDLK_MINUS, kModAlt | kModShift};
    bindings.focusPaneLeft = HotkeySpec{"alt+left", SDLK_LEFT, kModAlt};
    bindings.focusPaneRight = HotkeySpec{"alt+right", SDLK_RIGHT, kModAlt};
    bindings.focusPaneUp = HotkeySpec{"alt+up", SDLK_UP, kModAlt};
    bindings.focusPaneDown = HotkeySpec{"alt+down", SDLK_DOWN, kModAlt};
    bindings.resizePaneLeft =
        HotkeySpec{"alt+shift+left", SDLK_LEFT, kModAlt | kModShift};
    bindings.resizePaneRight =
        HotkeySpec{"alt+shift+right", SDLK_RIGHT, kModAlt | kModShift};
    bindings.resizePaneUp =
        HotkeySpec{"alt+shift+up", SDLK_UP, kModAlt | kModShift};
    bindings.resizePaneDown =
        HotkeySpec{"alt+shift+down", SDLK_DOWN, kModAlt | kModShift};
    InputRouter router;

    auto press = [&](SDL_Keycode key, SDL_Keymod mods,
                     bool repeat = false) {
        KeyInput in;
        in.key = key;
        in.mods = mods;
        in.repeat = repeat;
        return router.keyDown(in, bindings, 3);
    };

    InputActions actions = press(SDLK_EQUALS, SDL_KMOD_ALT | SDL_KMOD_SHIFT);
    CHECK(has(actions, InputActionType::SplitVertical));
    CHECK(has(actions, InputActionType::Consume));

    actions = press(SDLK_MINUS, SDL_KMOD_ALT | SDL_KMOD_SHIFT);
    CHECK(has(actions, InputActionType::SplitHorizontal));

    actions = press(SDLK_LEFT, SDL_KMOD_ALT);
    CHECK(has(actions, InputActionType::FocusPaneLeft));
    actions = press(SDLK_RIGHT, SDL_KMOD_ALT);
    CHECK(has(actions, InputActionType::FocusPaneRight));
    actions = press(SDLK_UP, SDL_KMOD_ALT);
    CHECK(has(actions, InputActionType::FocusPaneUp));
    actions = press(SDLK_DOWN, SDL_KMOD_ALT);
    CHECK(has(actions, InputActionType::FocusPaneDown));

    // Split/focus fire once per press; a repeat is swallowed but does not
    // repeat the action and never leaks the chord to the shell.
    actions = press(SDLK_EQUALS, SDL_KMOD_ALT | SDL_KMOD_SHIFT, true);
    CHECK(!has(actions, InputActionType::SplitVertical));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // Resize repeats: holding the arrow keeps moving the divider, and the
    // repeat is still consumed.
    actions = press(SDLK_RIGHT, SDL_KMOD_ALT | SDL_KMOD_SHIFT);
    CHECK(has(actions, InputActionType::ResizePaneRight));
    actions = press(SDLK_RIGHT, SDL_KMOD_ALT | SDL_KMOD_SHIFT, true);
    CHECK(has(actions, InputActionType::ResizePaneRight));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    actions = press(SDLK_LEFT, SDL_KMOD_ALT | SDL_KMOD_SHIFT);
    CHECK(has(actions, InputActionType::ResizePaneLeft));
    actions = press(SDLK_UP, SDL_KMOD_ALT | SDL_KMOD_SHIFT);
    CHECK(has(actions, InputActionType::ResizePaneUp));
    actions = press(SDLK_DOWN, SDL_KMOD_ALT | SDL_KMOD_SHIFT);
    CHECK(has(actions, InputActionType::ResizePaneDown));
}

// clear_screen rides the ordinary binding table: the chord is consumed and
// fires once, repeat is swallowed, an empty binding falls through, and there
// is no action without a live session to clear.
void testClearScreenBinding() {
    InputBindings bindings;
    bindings.clearScreen = HotkeySpec{"super+k", SDLK_K, kModSuper};
    InputRouter router;

    KeyInput key;
    key.key = SDLK_K;
    key.mods = SDL_KMOD_GUI;
    InputActions actions = router.keyDown(key, bindings, 3);
    CHECK(has(actions, InputActionType::ClearScreen));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // Auto-repeat is swallowed but must not clear again.
    key.repeat = true;
    actions = router.keyDown(key, bindings, 3);
    CHECK(!has(actions, InputActionType::ClearScreen));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // The Linux default chord is Ctrl-modified; it must not leak a control
    // byte to the shell.
    bindings.clearScreen =
        HotkeySpec{"ctrl+shift+k", SDLK_K, kModCtrl | kModShift};
    KeyInput linux;
    linux.key = SDLK_K;
    linux.mods = SDL_KMOD_CTRL | SDL_KMOD_SHIFT;
    actions = router.keyDown(linux, bindings, 3);
    CHECK(has(actions, InputActionType::ClearScreen));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // No live session: nothing to clear and no shell to redraw.
    actions = router.keyDown(linux, bindings, 0);
    CHECK(!has(actions, InputActionType::ClearScreen));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // An empty binding ("") must not match anything.
    bindings.clearScreen = HotkeySpec{};
    actions = router.keyDown(linux, bindings, 3);
    CHECK(!has(actions, InputActionType::ClearScreen));
    CHECK(has(actions, InputActionType::ForwardKey));
}

// font_zoom_in/out/reset ride the ordinary binding table: each chord fires
// once per press, a repeat is swallowed without zooming again, and both
// platform default shapes are matched.
void testFontZoomBindings() {
    InputBindings bindings;
    bindings.fontZoomIn = HotkeySpec{"super+equal", SDLK_EQUALS, kModSuper};
    bindings.fontZoomOut = HotkeySpec{"super+minus", SDLK_MINUS, kModSuper};
    bindings.fontZoomReset = HotkeySpec{"super+0", SDLK_0, kModSuper};
    InputRouter router;

    auto press = [&](SDL_Keycode key, SDL_Keymod mods, bool repeat = false) {
        KeyInput in;
        in.key = key;
        in.mods = mods;
        in.repeat = repeat;
        return router.keyDown(in, bindings, 3);
    };

    InputActions actions = press(SDLK_EQUALS, SDL_KMOD_GUI);
    CHECK(has(actions, InputActionType::FontZoomIn));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    actions = press(SDLK_MINUS, SDL_KMOD_GUI);
    CHECK(has(actions, InputActionType::FontZoomOut));
    CHECK(has(actions, InputActionType::Consume));

    actions = press(SDLK_0, SDL_KMOD_GUI);
    CHECK(has(actions, InputActionType::FontZoomReset));
    CHECK(has(actions, InputActionType::Consume));

    // Edge-triggered: holding the chord consumes the repeat but must not run
    // the size through the range.
    actions = press(SDLK_EQUALS, SDL_KMOD_GUI, true);
    CHECK(!has(actions, InputActionType::FontZoomIn));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // The Linux defaults are Ctrl+Shift chords; they must not leak a control
    // byte to the shell.
    bindings.fontZoomIn =
        HotkeySpec{"ctrl+shift+equal", SDLK_EQUALS, kModCtrl | kModShift};
    bindings.fontZoomOut =
        HotkeySpec{"ctrl+shift+minus", SDLK_MINUS, kModCtrl | kModShift};
    bindings.fontZoomReset =
        HotkeySpec{"ctrl+shift+0", SDLK_0, kModCtrl | kModShift};
    actions = press(SDLK_EQUALS, SDL_KMOD_CTRL | SDL_KMOD_SHIFT);
    CHECK(has(actions, InputActionType::FontZoomIn));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));
    actions = press(SDLK_MINUS, SDL_KMOD_CTRL | SDL_KMOD_SHIFT);
    CHECK(has(actions, InputActionType::FontZoomOut));
    actions = press(SDLK_0, SDL_KMOD_CTRL | SDL_KMOD_SHIFT);
    CHECK(has(actions, InputActionType::FontZoomReset));

    // Zoom is window chrome, not terminal input: it still fires with no live
    // session. An empty binding matches nothing.
    KeyInput noTab;
    noTab.key = SDLK_EQUALS;
    noTab.mods = SDL_KMOD_CTRL | SDL_KMOD_SHIFT;
    actions = router.keyDown(noTab, bindings, 0);
    CHECK(has(actions, InputActionType::FontZoomIn));
    CHECK(has(actions, InputActionType::Consume));
    bindings.fontZoomIn = HotkeySpec{};
    actions = router.keyDown(noTab, bindings, 0);
    CHECK(!has(actions, InputActionType::FontZoomIn));
}

// toggle_pane_zoom rides the pane binding table: the chord fires once per
// press, auto-repeat is swallowed without flipping the layout again, and no
// byte reaches the shell.
void testPaneZoomBinding() {
    InputBindings bindings;
    bindings.togglePaneZoom =
        HotkeySpec{"alt+shift+z", SDLK_Z, kModAlt | kModShift};
    InputRouter router;

    auto press = [&](SDL_Keycode key, uint16_t mods, bool repeat = false) {
        KeyInput in;
        in.key = key;
        in.mods = mods;
        in.repeat = repeat;
        return router.keyDown(in, bindings, 3);
    };

    InputActions actions = press(SDLK_Z, SDL_KMOD_ALT | SDL_KMOD_SHIFT);
    CHECK(has(actions, InputActionType::TogglePaneZoom));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // Edge-triggered: a held chord consumes the repeat but must not toggle.
    actions = press(SDLK_Z, SDL_KMOD_ALT | SDL_KMOD_SHIFT, true);
    CHECK(!has(actions, InputActionType::TogglePaneZoom));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // Both modifiers are part of the chord; Alt+Z alone stays shell input.
    actions = press(SDLK_Z, SDL_KMOD_ALT);
    CHECK(!has(actions, InputActionType::TogglePaneZoom));
    CHECK(has(actions, InputActionType::ForwardKey));

    // The zoom state is per tab, so the chord works with any tab count; with
    // no tab at all App ignores it. An empty binding matches nothing.
    KeyInput chord;
    chord.key = SDLK_Z;
    chord.mods = SDL_KMOD_ALT | SDL_KMOD_SHIFT;
    actions = router.keyDown(chord, bindings, 0);
    CHECK(has(actions, InputActionType::TogglePaneZoom));
    bindings.togglePaneZoom = HotkeySpec{};
    actions = router.keyDown(chord, bindings, 3);
    CHECK(!has(actions, InputActionType::TogglePaneZoom));
    CHECK(has(actions, InputActionType::ForwardKey));
}

// The fixed tab-number chords: only the platform default modifiers match,
// every digit maps to its 0-based tab position, and an index past the open
// tabs is swallowed without switching. A user binding on the same chord wins.
void testTabIndexBindings() {
    const InputBindings bindings;
    InputRouter router;
    const uint16_t mods = tabIndexModifierMask();
#if defined(__APPLE__)
    CHECK(mods == SDL_KMOD_GUI);
#else
    CHECK(mods == static_cast<uint16_t>(SDL_KMOD_CTRL | SDL_KMOD_SHIFT));
#endif

    auto press = [&](SDL_Keycode key, uint16_t chordMods,
                     std::size_t tabCount, bool repeat = false) {
        KeyInput in;
        in.key = key;
        in.mods = chordMods;
        in.repeat = repeat;
        return router.keyDown(in, bindings, tabCount);
    };

    for (int digit = 1; digit <= 9; ++digit) {
        const InputActions actions = press(
            static_cast<SDL_Keycode>(SDLK_1 + digit - 1), mods, 9);
        const InputAction* action =
            find(actions, InputActionType::ActivateTabIndex);
        CHECK(action != nullptr);
        CHECK(action != nullptr && action->index == digit - 1);
        CHECK(has(actions, InputActionType::Consume));
        CHECK(!has(actions, InputActionType::ForwardKey));
    }

    // Real SDL events carry the left/right modifier bits, not only the
    // combined mask; both sides must match.
#if defined(__APPLE__)
    const uint16_t leftChord = SDL_KMOD_LGUI;
    const uint16_t rightChord = SDL_KMOD_RGUI;
#else
    const uint16_t leftChord =
        static_cast<uint16_t>(SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT);
    const uint16_t rightChord =
        static_cast<uint16_t>(SDL_KMOD_RCTRL | SDL_KMOD_RSHIFT);
#endif
    for (const uint16_t chord : {leftChord, rightChord}) {
        const InputActions actions = press(SDLK_1, chord, 9);
        const InputAction* action =
            find(actions, InputActionType::ActivateTabIndex);
        CHECK(action != nullptr);
        CHECK(action != nullptr && action->index == 0);
    }

#if defined(__APPLE__)
    // Cmd+Shift+1 is not the tab-number chord even though Cmd is held.
    const InputActions cmdShift = press(
        SDLK_1, static_cast<uint16_t>(SDL_KMOD_LGUI | SDL_KMOD_LSHIFT), 9);
    CHECK(!has(cmdShift, InputActionType::ActivateTabIndex));
    CHECK(has(cmdShift, InputActionType::ForwardKey));
#endif

    // Past the last tab: consumed, but no switch.
    InputActions actions = press(SDLK_3, mods, 2);
    CHECK(!has(actions, InputActionType::ActivateTabIndex));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // Auto-repeat is swallowed and does not switch again.
    actions = press(SDLK_3, mods, 3, true);
    CHECK(!has(actions, InputActionType::ActivateTabIndex));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // No tab: nothing to switch, nothing forwarded.
    actions = press(SDLK_3, mods, 0);
    CHECK(!has(actions, InputActionType::ActivateTabIndex));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // Only digits 1..9 on the platform chord count.
    actions = press(SDLK_0, mods, 9);
    CHECK(!has(actions, InputActionType::ActivateTabIndex));
    CHECK(has(actions, InputActionType::ForwardKey));

    KeyInput keypad;  // keypad digits are not the fixed chord
    keypad.key = SDLK_KP_1;
    keypad.mods = mods;
    actions = router.keyDown(keypad, bindings, 9);
    CHECK(!has(actions, InputActionType::ActivateTabIndex));
    CHECK(has(actions, InputActionType::ForwardKey));

    // The other platform's default modifiers are not a tab switch.
    KeyInput foreign;
    foreign.key = SDLK_1;
#if defined(__APPLE__)
    foreign.mods = SDL_KMOD_CTRL | SDL_KMOD_SHIFT;
#else
    foreign.mods = SDL_KMOD_GUI;
#endif
    actions = router.keyDown(foreign, bindings, 9);
    CHECK(!has(actions, InputActionType::ActivateTabIndex));
    CHECK(has(actions, InputActionType::ForwardKey));

    // An extra modifier disqualifies the chord.
    KeyInput extra;
    extra.key = SDLK_1;
    extra.mods = static_cast<uint16_t>(mods | SDL_KMOD_ALT);
    actions = router.keyDown(extra, bindings, 9);
    CHECK(!has(actions, InputActionType::ActivateTabIndex));
    CHECK(has(actions, InputActionType::ForwardKey));

    // A user binding on the same chord wins.
    InputBindings user;
#if defined(__APPLE__)
    user.fontZoomIn = HotkeySpec{"super+1", SDLK_1, kModSuper};
#else
    user.fontZoomIn =
        HotkeySpec{"ctrl+shift+1", SDLK_1, kModCtrl | kModShift};
#endif
    KeyInput first;
    first.key = SDLK_1;
    first.mods = mods;
    actions = router.keyDown(first, user, 9);
    CHECK(has(actions, InputActionType::FontZoomIn));
    CHECK(!has(actions, InputActionType::ActivateTabIndex));
}

void testTextInputSuppression() {
    // A bound chord's composed character (Option+Shift+= -> ±) is swallowed
    // while a consumed press is pending. Search text and IME commits are real
    // user input and must never be swallowed.
    CHECK(textInputConsumedByBinding(false, false, 1));
    CHECK(textInputConsumedByBinding(false, false, 2));
    CHECK(!textInputConsumedByBinding(false, false, 0));
    CHECK(!textInputConsumedByBinding(true, false, 1));
    CHECK(!textInputConsumedByBinding(false, true, 1));
}

void testMenuOwnershipAndSwallow() {
    const TabBarOverlay bar = makeBar(900);
    const PointerScene scene = makeScene(bar);
    InputRouter router;

    // Right-click opens the panel at the pointer.
    InputActions actions =
        router.pointerDown(pressAt(300.0f, 200.0f, kMouseRight), scene);
    CHECK(has(actions, InputActionType::OpenContextMenu));
    CHECK(router.menuOpen());
    const MenuGeometry geometry = router.menuGeometry();
    CHECK(geometry.x == 300);
    CHECK(geometry.y == 200);
    CHECK(geometry.w > 0 && geometry.h > 0);
    CHECK(geometry.itemHeight > 0);
    // The panel grows with the fixed row count, not with the old 3 rows.
    CHECK(geometry.h ==
          geometry.itemHeight * kMenuItemCount + 2 * kMenuPadding);

    // Choosing "Paste" closes the menu and consumes the press; the matching
    // release is still the menu's, not the grid's.
    PointerButtonInput click;
    click.x = static_cast<float>(geometry.x + 4);
    click.y = static_cast<float>(geometry.y + kMenuPadding +
                                 geometry.itemHeight + 2);
    click.button = kMouseLeft;
    click.down = true;
    actions = router.pointerDown(click, scene);
    CHECK(has(actions, InputActionType::MenuPaste));
    CHECK(has(actions, InputActionType::CloseContextMenu));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!router.menuOpen());

    click.down = false;
    actions = router.pointerUp(click, scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::SelectionFinish));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // All nine rows map to their action, in enum order. The zoom row sits
    // between Clear Screen and Settings.
    CHECK(kMenuItemCount == 9);
    // kMenuEntries is the single source of row order: row i is item i.
    for (int item = 0; item < kMenuItemCount; ++item) {
        CHECK(kMenuEntries[static_cast<std::size_t>(item)].item ==
              static_cast<MenuItem>(item));
    }
    CHECK(static_cast<int>(MenuItem::TogglePaneZoom) == 7);
    CHECK(static_cast<int>(MenuItem::Settings) == 8);
    const InputActionType expected[] = {
        InputActionType::MenuCopy,
        InputActionType::MenuPaste,
        InputActionType::MenuNewTab,
        InputActionType::MenuSplitRight,
        InputActionType::MenuSplitDown,
        InputActionType::MenuClosePane,
        InputActionType::MenuClearScreen,
        InputActionType::MenuTogglePaneZoom,
        InputActionType::MenuSettings};
    for (int item = 0; item < kMenuItemCount; ++item) {
        router.pointerDown(pressAt(300.0f, 200.0f, kMouseRight), scene);
        PointerButtonInput row = pressAt(
            static_cast<float>(geometry.x + 4),
            static_cast<float>(geometry.y + kMenuPadding +
                               geometry.itemHeight * item + 2));
        actions = router.pointerDown(row, scene);
        CHECK(has(actions, expected[item]));
        CHECK(has(actions, InputActionType::Consume));
        CHECK(!router.menuOpen());
        row.down = false;
        actions = router.pointerUp(row, scene);
        CHECK(has(actions, InputActionType::Consume));
    }

    // The zoom row obeys the same enablement mask: with its bit clear it is
    // not a hover target and its click leaves the panel open and inert.
    constexpr uint16_t kAllRows =
        static_cast<uint16_t>((1u << kMenuItemCount) - 1u);
    PointerScene noZoom = scene;
    noZoom.menu.enabledMask = static_cast<uint16_t>(
        kAllRows & ~(1u << static_cast<int>(MenuItem::TogglePaneZoom)));
    InputRouter zoomRouter;
    (void)zoomRouter.pointerDown(pressAt(300.0f, 200.0f, kMouseRight),
                                 noZoom);
    const float zoomX = static_cast<float>(geometry.x + 4);
    const float zoomRowY = static_cast<float>(
        geometry.y + kMenuPadding +
        geometry.itemHeight * static_cast<int>(MenuItem::TogglePaneZoom) + 2);
    (void)zoomRouter.pointerMove(moveTo(zoomX, zoomRowY), noZoom);
    CHECK(zoomRouter.menuHover() == -1);
    actions = zoomRouter.pointerDown(pressAt(zoomX, zoomRowY), noZoom);
    CHECK(!has(actions, InputActionType::MenuTogglePaneZoom));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(zoomRouter.menuOpen());

    // A disabled row is not a hover target, swallows its click, stays open and
    // fires nothing. An enabled row right below still works afterwards.
    PointerScene disabled = scene;
    disabled.menu.enabledMask = static_cast<uint16_t>(
        kAllRows & ~(1u << static_cast<int>(MenuItem::Copy)));
    InputRouter disabledRouter;
    (void)disabledRouter.pointerDown(pressAt(300.0f, 200.0f, kMouseRight),
                                     disabled);
    CHECK(disabledRouter.menuOpen());
    const float menuX = static_cast<float>(geometry.x + 4);
    const float pasteRowY = static_cast<float>(
        geometry.y + kMenuPadding + geometry.itemHeight + 2);
    (void)disabledRouter.pointerMove(moveTo(menuX, pasteRowY), disabled);
    CHECK(disabledRouter.menuHover() == 1);
    (void)disabledRouter.pointerMove(
        moveTo(menuX,
               static_cast<float>(geometry.y + kMenuPadding + 2)),
        disabled);
    CHECK(disabledRouter.menuHover() == -1);

    PointerButtonInput copyRow = pressAt(
        menuX, static_cast<float>(geometry.y + kMenuPadding + 2));
    actions = disabledRouter.pointerDown(copyRow, disabled);
    CHECK(!has(actions, InputActionType::MenuCopy));
    CHECK(!has(actions, InputActionType::CloseContextMenu));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(disabledRouter.menuOpen());
    copyRow.down = false;
    actions = disabledRouter.pointerUp(copyRow, disabled);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::SelectionFinish));

    PointerButtonInput pasteRow = pressAt(menuX, pasteRowY);
    actions = disabledRouter.pointerDown(pasteRow, disabled);
    CHECK(has(actions, InputActionType::MenuPaste));
    CHECK(has(actions, InputActionType::CloseContextMenu));
    CHECK(!has(actions, InputActionType::MenuCopy));
    CHECK(!disabledRouter.menuOpen());

    // While the menu is open it owns a click that lands where a tab is drawn:
    // the strip must not activate or close it underneath.
    router.pointerDown(pressAt(300.0f, 200.0f, kMouseRight), scene);
    CHECK(router.menuOpen());
    PointerButtonInput tabClick =
        pressAt(static_cast<float>(bar.items[1].rect.x + 2),
                static_cast<float>(bar.items[1].rect.y + 2));
    actions = router.pointerDown(tabClick, scene);
    CHECK(!has(actions, InputActionType::ActivateTab));
    CHECK(!has(actions, InputActionType::CloseTab));
    CHECK(has(actions, InputActionType::CloseContextMenu));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!router.menuOpen());
}

void testTabBarPressRelease() {
    const TabBarOverlay bar = makeBar(900);
    const PointerScene scene = makeScene(bar);
    InputRouter router;

    const TabBarItem& second = bar.items[1];
    PointerButtonInput down = pressAt(
        static_cast<float>(second.rect.x + 2),
        static_cast<float>(second.rect.y + 2));
    down.cellX = 5;
    down.cellY = 5;
    InputActions actions = router.pointerDown(down, scene);
    CHECK(has(actions, InputActionType::ActivateTab));
    CHECK(has(actions, InputActionType::Consume));

    // The release belongs to the strip even though it lands on the grid.
    PointerButtonInput up = releaseAt(400.0f, 300.0f);
    up.cellX = 40;
    up.cellY = 12;
    actions = router.pointerUp(up, scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::SelectionFinish));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // During the show/hide animation bar-area input is swallowed and never
    // leaves a press flag behind.
    const PointerScene animating = makeScene(bar, true, false);
    down.down = true;
    down.x = 5.0f;
    down.y = 5.0f;
    actions = router.pointerDown(down, animating);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ActivateTab));
    actions = router.pointerUp(releaseAt(5.0f, 5.0f), animating);
    CHECK(has(actions, InputActionType::Consume));

    // A press outside the strip clears a stale swallow: the next release must
    // not be eaten by an old bar press.
    InputRouter stale;
    (void)stale.pointerDown(down, scene);
    PointerButtonInput outside = pressAt(400.0f, 300.0f);
    outside.cellX = 3;
    outside.cellY = 4;
    actions = stale.pointerDown(outside, scene);
    CHECK(has(actions, InputActionType::SelectionStart));
    CHECK(!has(actions, InputActionType::Consume));

    PointerButtonInput outsideUp = releaseAt(400.0f, 300.0f);
    outsideUp.cellX = 3;
    outsideUp.cellY = 4;
    actions = stale.pointerUp(outsideUp, scene);
    CHECK(has(actions, InputActionType::SelectionFinish));
    CHECK(!has(actions, InputActionType::Consume));
}

void testDragOwnsReleaseOverStrip() {
    const TabBarOverlay bar = makeBar(900);
    const PointerScene scene = makeScene(bar);
    InputRouter router;

    PointerButtonInput down = pressAt(400.0f, 200.0f);
    down.cellX = 3;
    down.cellY = 4;
    down.timeMs = 1000;
    InputActions actions = router.pointerDown(down, scene);
    CHECK(has(actions, InputActionType::SelectionStart));

    // Dragging upwards over the strip must not hand the release to the bar:
    // the selection drag started first and owns it.
    PointerButtonInput up = releaseAt(20.0f, 5.0f);
    up.cellX = 1;
    up.cellY = 0;
    actions = router.pointerUp(up, scene);
    const InputAction* finish = find(actions, InputActionType::SelectionFinish);
    CHECK(finish != nullptr);
    CHECK(finish != nullptr && finish->updateEnd);
    CHECK(finish != nullptr && finish->x == 1 && finish->y == 0);
    CHECK(has(actions, InputActionType::MarkDirty));
    CHECK(!has(actions, InputActionType::Consume));
}

// Hiding the window cancels the live drag but keeps the selection. The router
// must stop extending it and the release must not claim an update.
void testCancelSelectionDrag() {
    const TabBarOverlay bar = makeBar(900);
    const PointerScene scene = makeScene(bar);
    InputRouter router;

    PointerButtonInput down = pressAt(400.0f, 200.0f, kMouseLeft, 1000);
    down.cellX = 3;
    down.cellY = 4;
    InputActions actions = router.pointerDown(down, scene);
    CHECK(has(actions, InputActionType::SelectionStart));

    (void)router.cancelSelectionDrag();

    // Motion is terminal input again, not a selection update.
    actions = router.pointerMove(moveTo(420.0f, 260.0f, 5, 8), scene);
    CHECK(!has(actions, InputActionType::SelectionUpdate));
    CHECK(has(actions, InputActionType::ForwardMouseMove));

    // The release finishes without extending; no stray drag remains.
    actions = router.pointerUp(releaseAt(420.0f, 260.0f), scene);
    const InputAction* finish = find(actions, InputActionType::SelectionFinish);
    CHECK(finish != nullptr);
    CHECK(finish != nullptr && !finish->updateEnd);
}

void testTabCrossRules() {
    const TabBarOverlay bar = makeBar(900);
    const PointerScene scene = makeScene(bar);

    // The active tab always paints its cross, so a click closes it.
    InputRouter active;
    const TabBarItem& activeItem = bar.items[0];
    CHECK(activeItem.showClose);
    PointerButtonInput click;
    click.x = static_cast<float>(activeItem.closeRect.x + 2);
    click.y = static_cast<float>(activeItem.closeRect.y + 2);
    click.button = kMouseLeft;
    click.down = true;
    InputActions actions = active.pointerDown(click, scene);
    const InputAction* close = find(actions, InputActionType::CloseTab);
    CHECK(close != nullptr);
    CHECK(close != nullptr && close->tabId == activeItem.id);
    CHECK(has(actions, InputActionType::Consume));

    // An idle, unhovered tab has no painted cross: the same area activates.
    InputRouter idle;
    const TabBarItem& idleItem = bar.items[1];
    CHECK(!idleItem.showClose);
    click.x = static_cast<float>(idleItem.closeRect.x + 2);
    click.y = static_cast<float>(idleItem.closeRect.y + 2);
    actions = idle.pointerDown(click, scene);
    const InputAction* activate = find(actions, InputActionType::ActivateTab);
    CHECK(activate != nullptr);
    CHECK(activate != nullptr && activate->tabId == idleItem.id);
    CHECK(!has(actions, InputActionType::CloseTab));

    // Hover first (the cross becomes visible), then the click closes.
    InputRouter hovered;
    actions = hovered.pointerMove(
        moveTo(static_cast<float>(idleItem.rect.x + 2),
               static_cast<float>(idleItem.rect.y + 2)),
        scene);
    CHECK(hovered.hoveredTabId() == idleItem.id);
    CHECK(hovered.hoveredCloseId() == 0);

    const TabBarOverlay hoverBar = makeBar(900, idleItem.id, 0);
    actions = hovered.pointerMove(
        moveTo(static_cast<float>(idleItem.closeRect.x + 2),
               static_cast<float>(idleItem.closeRect.y + 2)),
        makeScene(hoverBar));
    CHECK(hovered.hoveredCloseId() == idleItem.id);

    const TabBarOverlay closeBar = makeBar(900, idleItem.id, idleItem.id);
    click.x = static_cast<float>(idleItem.closeRect.x + 2);
    click.y = static_cast<float>(idleItem.closeRect.y + 2);
    actions = hovered.pointerDown(click, makeScene(closeBar));
    close = find(actions, InputActionType::CloseTab);
    CHECK(close != nullptr);
    CHECK(close != nullptr && close->tabId == idleItem.id);
}

// A movable tab bar holds the click until release: a small wobble is still a
// click, a drag past 4 pt becomes a window move, and the drag never also
// activates the tab under the press.
void testWindowMoveThreshold() {
    const TabBarOverlay bar = makeBar(900);
    PointerScene scene = makeScene(bar);
    scene.windowMovable = true;
    InputRouter router;

    const TabBarItem& second = bar.items[1];
    const float px = static_cast<float>(second.rect.x + 2);
    const float py = static_cast<float>(second.rect.y + 2);
    InputActions actions = router.pointerDown(pressAt(px, py), scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ActivateTab));

    // Exactly at the threshold is still a click; 4.5 pt is a drag.
    actions = router.pointerMove(moveTo(px + 4.0f, py), scene);
    CHECK(!has(actions, InputActionType::BeginWindowMove));
    CHECK(has(actions, InputActionType::Consume));

    actions = router.pointerMove(moveTo(px + 4.5f, py), scene);
    CHECK(has(actions, InputActionType::BeginWindowMove));
    CHECK(!has(actions, InputActionType::ActivateTab));

    // The drag owns motion and release: nothing reaches the terminal.
    actions = router.pointerMove(moveTo(px + 40.0f, py + 20.0f), scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseMove));

    actions = router.pointerUp(releaseAt(px + 40.0f, py + 20.0f), scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ActivateTab));
}

// A compositor move can end without delivering the pointer-up. The next press
// must drop the stale move state and route normally instead of swallowing
// every later motion.
void testWindowMoveLostReleaseRecovers() {
    const TabBarOverlay bar = makeBar(900);
    PointerScene scene = makeScene(bar);
    scene.windowMovable = true;
    const TabBarItem& second = bar.items[1];
    const float px = static_cast<float>(second.rect.x + 2);
    const float py = static_cast<float>(second.rect.y + 2);

    InputRouter router;
    (void)router.pointerDown(pressAt(px, py), scene);
    InputActions actions = router.pointerMove(moveTo(px + 40.0f, py), scene);
    CHECK(has(actions, InputActionType::BeginWindowMove));

    // Lost release: a fresh press on the tab starts a normal click candidate.
    actions = router.pointerDown(pressAt(px, py), scene);
    CHECK(!has(actions, InputActionType::ActivateTab));
    CHECK(has(actions, InputActionType::Consume));
    actions = router.pointerUp(releaseAt(px, py), scene);
    const InputAction* activate =
        find(actions, InputActionType::ActivateTab);
    CHECK(activate != nullptr && activate->tabId == second.id);
}

MarkerRailOverlay makeRail();

// After the threshold the App hands the drag to the compositor and drops the
// router's move claim. Motion must resume hover (tab, close cross, rail
// tooltip) immediately without another click, while the late release still
// belongs to the strip and never reaches the shell.
void testCompositorMoveHandoffRestoresHover() {
    const TabBarOverlay bar = makeBar(900);
    const MarkerRailOverlay rail = makeRail();
    PointerScene scene = makeScene(bar);
    scene.windowMovable = true;
    scene.rail = &rail;
    const TabBarItem& second = bar.items[1];
    const float px = static_cast<float>(second.rect.x + 2);
    const float py = static_cast<float>(second.rect.y + 2);

    InputRouter router;
    InputActions actions = router.pointerDown(pressAt(px, py), scene);
    CHECK(has(actions, InputActionType::Consume));
    actions = router.pointerMove(moveTo(px + 8.0f, py), scene);
    CHECK(has(actions, InputActionType::BeginWindowMove));
    CHECK(router.windowMoveStarted());

    // App's compositor handoff cancels the move claim, leaving the strip press
    // swallowed until its release.
    router.cancelWindowMove();
    CHECK(!router.windowMoveStarted());

    // Motion over another tab restores hover and is not swallowed.
    const TabBarItem& first = bar.items[0];
    actions = router.pointerMove(
        moveTo(static_cast<float>(first.rect.x + 20),
               static_cast<float>(first.rect.y + 2)),
        scene);
    CHECK(router.hoveredTabId() == first.id);
    CHECK(!has(actions, InputActionType::Consume));
    CHECK(has(actions, InputActionType::MarkDirty));

    // The active tab's close cross becomes hoverable again.
    CHECK(first.closeRect.w > 0);
    actions = router.pointerMove(
        moveTo(static_cast<float>(first.closeRect.x + 2),
               static_cast<float>(first.closeRect.y + 2)),
        scene);
    CHECK(router.hoveredCloseId() == first.id);

    // Rail hover (which drives the tooltip) updates too.
    const RailDash& dash = rail.dashes[1];
    actions = router.pointerMove(
        moveTo(static_cast<float>(dash.rect.x + 1),
               static_cast<float>(dash.rect.y + 1)),
        scene);
    CHECK(router.railHoveredCommand() == dash.index);
    CHECK(!has(actions, InputActionType::ForwardMouseMove));

    // The late release still belongs to the strip: consumed, no tab click and
    // nothing forwarded to a mouse-reporting terminal.
    actions = router.pointerUp(releaseAt(px + 8.0f, py), scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ActivateTab));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    CHECK(!has(actions, InputActionType::SelectionFinish));
}

// Every strip control (tab, close cross, plus, gear) keeps working: the action
// moves from press to release and reports the same id/kind.
void testDeferredTabClickFiresOnRelease() {
    const TabBarOverlay bar = makeBar(900);
    PointerScene scene = makeScene(bar);
    scene.windowMovable = true;

    const TabBarItem& second = bar.items[1];
    const float px = static_cast<float>(second.rect.x + 2);
    const float py = static_cast<float>(second.rect.y + 2);
    InputRouter tabRouter;
    InputActions actions = tabRouter.pointerDown(pressAt(px, py), scene);
    CHECK(!has(actions, InputActionType::ActivateTab));
    actions = tabRouter.pointerUp(releaseAt(px, py), scene);
    const InputAction* activate = find(actions, InputActionType::ActivateTab);
    CHECK(activate != nullptr && activate->tabId == second.id);
    CHECK(has(actions, InputActionType::Consume));

    // Close cross on the active tab.
    const TabBarItem& active = bar.items[0];
    CHECK(active.closeRect.w > 0);
    const float cx = static_cast<float>(active.closeRect.x + 2);
    const float cy = static_cast<float>(active.closeRect.y + 2);
    InputRouter closeRouter;
    actions = closeRouter.pointerDown(pressAt(cx, cy), scene);
    CHECK(!has(actions, InputActionType::CloseTab));
    actions = closeRouter.pointerUp(releaseAt(cx, cy), scene);
    const InputAction* close = find(actions, InputActionType::CloseTab);
    CHECK(close != nullptr && close->tabId == active.id);

    // Gear and plus.
    if (bar.gearRect.w > 0) {
        InputRouter gearRouter;
        const float gx = static_cast<float>(bar.gearRect.x + 2);
        const float gy = static_cast<float>(bar.gearRect.y + 2);
        actions = gearRouter.pointerDown(pressAt(gx, gy), scene);
        CHECK(!has(actions, InputActionType::OpenSettings));
        actions = gearRouter.pointerUp(releaseAt(gx, gy), scene);
        CHECK(has(actions, InputActionType::OpenSettings));
    }
    if (bar.plusRect.w > 0) {
        InputRouter plusRouter;
        const float x = static_cast<float>(bar.plusRect.x + 2);
        const float y = static_cast<float>(bar.plusRect.y + 2);
        actions = plusRouter.pointerDown(pressAt(x, y), scene);
        CHECK(!has(actions, InputActionType::NewTab));
        actions = plusRouter.pointerUp(releaseAt(x, y), scene);
        CHECK(has(actions, InputActionType::NewTab));
    }
}

// Double-click on the strip's title-bar area zooms the window: the first
// click still selects a tab, the second reports the zoom instead of selecting
// twice, and the strip controls keep their own actions.
void testTabBarDoubleClickZooms() {
    const TabBarOverlay bar = makeBar(900);
    PointerScene scene = makeScene(bar);
    scene.windowMovable = true;
    const TabBarItem& second = bar.items[1];
    const float px = static_cast<float>(second.rect.x + 2);
    const float py = static_cast<float>(second.rect.y + 2);

    // First click: the deferred activation fires on release.
    InputRouter router;
    PointerButtonInput down = pressAt(px, py);
    down.clicks = 1;
    InputActions actions = router.pointerDown(down, scene);
    CHECK(!has(actions, InputActionType::ActivateTab));
    actions = router.pointerUp(releaseAt(px, py), scene);
    CHECK(has(actions, InputActionType::ActivateTab));
    CHECK(!has(actions, InputActionType::ToggleWindowZoom));

    // Second click: zoom, and no second activation.
    down = pressAt(px, py);
    down.clicks = 2;
    actions = router.pointerDown(down, scene);
    CHECK(!has(actions, InputActionType::ToggleWindowZoom));  // held to up
    actions = router.pointerUp(releaseAt(px, py), scene);
    CHECK(has(actions, InputActionType::ToggleWindowZoom));
    CHECK(!has(actions, InputActionType::ActivateTab));

    // Triple-click: the second click already zoomed; the third must not
    // zoom back. It falls back to the normal tab action.
    down = pressAt(px, py);
    down.clicks = 3;
    actions = router.pointerDown(down, scene);
    actions = router.pointerUp(releaseAt(px, py), scene);
    CHECK(!has(actions, InputActionType::ToggleWindowZoom));
    CHECK(has(actions, InputActionType::ActivateTab));

    // The empty part of the strip zooms too.
    const TabBarOverlay oneTab = makeBar(900, 0, 0, 1);
    PointerScene emptyScene = makeScene(oneTab);
    emptyScene.windowMovable = true;
    InputRouter emptyRouter;
    PointerButtonInput empty = pressAt(600.0f, 5.0f);
    empty.clicks = 2;
    actions = emptyRouter.pointerDown(empty, emptyScene);
    actions = emptyRouter.pointerUp(releaseAt(600.0f, 5.0f), emptyScene);
    CHECK(has(actions, InputActionType::ToggleWindowZoom));

    // The close cross and plus stay controls: a double-click there never
    // turns into a window zoom.
    const TabBarItem& active = bar.items[0];
    CHECK(active.closeRect.w > 0);
    InputRouter closeRouter;
    PointerButtonInput close =
        pressAt(static_cast<float>(active.closeRect.x + 2),
                static_cast<float>(active.closeRect.y + 2));
    close.clicks = 2;
    actions = closeRouter.pointerDown(close, scene);
    actions = closeRouter.pointerUp(releaseAt(close.x, close.y), scene);
    CHECK(!has(actions, InputActionType::ToggleWindowZoom));

    if (bar.plusRect.w > 0) {
        InputRouter plusRouter;
        PointerButtonInput plus =
            pressAt(static_cast<float>(bar.plusRect.x + 2),
                    static_cast<float>(bar.plusRect.y + 2));
        plus.clicks = 2;
        actions = plusRouter.pointerDown(plus, scene);
        actions = plusRouter.pointerUp(releaseAt(plus.x, plus.y), scene);
        CHECK(!has(actions, InputActionType::ToggleWindowZoom));
        CHECK(has(actions, InputActionType::NewTab));
    }
}

// The move candidacy is gated on the platform, the animation and external
// cancellation.
void testWindowMoveGate() {
    const TabBarOverlay bar = makeBar(900);
    const TabBarItem& second = bar.items[1];
    const float px = static_cast<float>(second.rect.x + 2);
    const float py = static_cast<float>(second.rect.y + 2);

    // Not movable (Wayland): the click fires immediately and a drag never
    // produces BeginWindowMove.
    {
        PointerScene scene = makeScene(bar);
        InputRouter router;
        InputActions actions = router.pointerDown(pressAt(px, py), scene);
        CHECK(has(actions, InputActionType::ActivateTab));
        actions = router.pointerMove(moveTo(px + 40.0f, py), scene);
        CHECK(!has(actions, InputActionType::BeginWindowMove));
    }

    // Animating: bar input is swallowed and leaves no press behind.
    {
        PointerScene scene = makeScene(bar, true, false);
        scene.windowMovable = true;
        InputRouter router;
        InputActions actions = router.pointerDown(pressAt(px, py), scene);
        CHECK(!has(actions, InputActionType::ActivateTab));
        actions = router.pointerMove(moveTo(px + 40.0f, py), scene);
        CHECK(!has(actions, InputActionType::BeginWindowMove));
        actions = router.pointerUp(releaseAt(px + 40.0f, py), scene);
        CHECK(has(actions, InputActionType::Consume));
        CHECK(!has(actions, InputActionType::ActivateTab));
    }

    // Hiding the window cancels an armed press: the release must not fire it.
    {
        PointerScene scene = makeScene(bar);
        scene.windowMovable = true;
        InputRouter router;
        (void)router.pointerDown(pressAt(px, py), scene);
        router.clearTabBarPress();
        InputActions actions = router.pointerUp(releaseAt(px, py), scene);
        CHECK(!has(actions, InputActionType::ActivateTab));
    }

    // Right/middle presses keep their immediate meaning: only the left button
    // becomes a window-move candidate.
    {
        PointerScene scene = makeScene(bar);
        scene.windowMovable = true;
        InputRouter router;
        const InputActions actions =
            router.pointerDown(pressAt(px, py, kMouseRight), scene);
        CHECK(!has(actions, InputActionType::BeginWindowMove));
        CHECK(has(actions, InputActionType::Consume));
    }

    // A press on the grid is not a window-move candidate.
    {
        PointerScene scene = makeScene(bar);
        scene.windowMovable = true;
        InputRouter router;
        const InputActions actions =
            router.pointerDown(pressAt(400.0f, 300.0f), scene);
        CHECK(has(actions, InputActionType::SelectionStart));
    }

    // App could not start the move it was told about (the button was already
    // up, or the window position could not be read): the router must stop
    // claiming motion, or every later move would be swallowed with nothing
    // moving the window. The press's release still belongs to the strip.
    {
        PointerScene scene = makeScene(bar);
        scene.windowMovable = true;
        InputRouter router;
        (void)router.pointerDown(pressAt(px, py), scene);
        InputActions actions =
            router.pointerMove(moveTo(px + 40.0f, py), scene);
        CHECK(has(actions, InputActionType::BeginWindowMove));
        router.cancelWindowMove();
        actions = router.pointerMove(moveTo(px + 80.0f, py), scene);
        CHECK(!has(actions, InputActionType::Consume));
        actions = router.pointerUp(releaseAt(px + 80.0f, py), scene);
        CHECK(has(actions, InputActionType::Consume));
        CHECK(!has(actions, InputActionType::ActivateTab));

        // The next press still arms and drags normally.
        actions = router.pointerDown(pressAt(px, py), scene);
        CHECK(has(actions, InputActionType::Consume));
        actions = router.pointerMove(moveTo(px + 40.0f, py), scene);
        CHECK(has(actions, InputActionType::BeginWindowMove));
    }
}

// Cmd (macOS) / Ctrl (elsewhere) on a tab body is a reorder drag: it uses the
// same 4 pt threshold as a window move but never moves the window, and the
// release reports the source id plus the drop slot. A plain drag keeps moving
// the window, and the fixed controls never reorder.
void testTabReorderDrag() {
    const TabBarOverlay bar = makeBar(900, 0, 0, 3);
    const PointerScene scene = makeScene(bar);
    const TabBarItem& first = bar.items[0];
    const TabBarItem& third = bar.items[2];
    const float px = static_cast<float>(first.rect.x + first.rect.w / 2);
    const float py = static_cast<float>(first.rect.y + first.rect.h / 2);
    const float tx = static_cast<float>(third.rect.x + third.rect.w / 2);

    // The reorder modifier follows the platform (Cmd on macOS, Ctrl on
    // Linux); the router reports the same bits the test feeds back in.
    const uint16_t reorderMods = tabReorderModifierMask();
    CHECK(reorderMods != 0);
    CHECK(tabReorderModifier(reorderMods));
    CHECK(!tabReorderModifier(SDL_KMOD_SHIFT));

    // A modified press holds the tab action: it must not activate before the
    // release decides between click and drag.
    InputRouter router;
    PointerButtonInput down = pressAt(px, py);
    down.mods = reorderMods;
    InputActions actions = router.pointerDown(down, scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ActivateTab));
    CHECK(!has(actions, InputActionType::BeginWindowMove));

    // Up to and including the threshold is still a click.
    actions = router.pointerMove(moveTo(px + 4.0f, py), scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::BeginWindowMove));

    // Crossing it starts the reorder drag, never a window move.
    actions = router.pointerMove(moveTo(tx, py), scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::BeginWindowMove));
    CHECK(!has(actions, InputActionType::ActivateTab));

    actions = router.pointerUp(releaseAt(tx, py), scene);
    const InputAction* reorder =
        find(actions, InputActionType::ReorderTab);
    CHECK(reorder != nullptr);
    CHECK(reorder != nullptr && reorder->tabId == first.id);
    CHECK(reorder != nullptr && reorder->index == 2);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ActivateTab));

    // A move that never crosses the threshold is a plain tab click.
    InputRouter clickRouter;
    down = pressAt(px, py);
    down.mods = reorderMods;
    actions = clickRouter.pointerDown(down, scene);
    actions = clickRouter.pointerMove(moveTo(px + 3.0f, py), scene);
    actions = clickRouter.pointerUp(releaseAt(px + 3.0f, py), scene);
    const InputAction* activate =
        find(actions, InputActionType::ActivateTab);
    CHECK(activate != nullptr && activate->tabId == first.id);
    CHECK(!has(actions, InputActionType::ReorderTab));

    // Dropping back on the dragged tab's own rect is a no-op.
    InputRouter selfRouter;
    down = pressAt(px, py);
    down.mods = reorderMods;
    actions = selfRouter.pointerDown(down, scene);
    actions = selfRouter.pointerMove(moveTo(px + 5.0f, py), scene);
    actions = selfRouter.pointerUp(releaseAt(px + 5.0f, py), scene);
    CHECK(!has(actions, InputActionType::ReorderTab));
    CHECK(has(actions, InputActionType::Consume));

    // Releasing outside the strip (below it, or over the fixed icons) never
    // reorders.
    InputRouter belowRouter;
    down = pressAt(px, py);
    down.mods = reorderMods;
    actions = belowRouter.pointerDown(down, scene);
    actions = belowRouter.pointerMove(moveTo(px + 20.0f, py), scene);
    actions = belowRouter.pointerUp(
        releaseAt(px + 20.0f, static_cast<float>(bar.height) + 10.0f), scene);
    CHECK(!has(actions, InputActionType::ReorderTab));

    InputRouter gearRouter;
    down = pressAt(px, py);
    down.mods = reorderMods;
    actions = gearRouter.pointerDown(down, scene);
    actions = gearRouter.pointerMove(moveTo(px + 20.0f, py), scene);
    actions = gearRouter.pointerUp(
        releaseAt(static_cast<float>(bar.gearRect.x + 2),
                  static_cast<float>(bar.gearRect.y + 2)),
        scene);
    CHECK(!has(actions, InputActionType::ReorderTab));

    // With a movable window the modifier still wins: the same press/drag does
    // not start a window move.
    {
        PointerScene movable = makeScene(bar);
        movable.windowMovable = true;
        InputRouter modRouter;
        down = pressAt(px, py);
        down.mods = reorderMods;
        actions = modRouter.pointerDown(down, movable);
        actions = modRouter.pointerMove(moveTo(tx, py), movable);
        CHECK(!has(actions, InputActionType::BeginWindowMove));
        actions = modRouter.pointerUp(releaseAt(tx, py), movable);
        reorder = find(actions, InputActionType::ReorderTab);
        CHECK(reorder != nullptr && reorder->tabId == first.id);
        CHECK(reorder != nullptr && reorder->index == 2);
    }

    // Without the modifier a drag still moves the window, and the release
    // never reorders.
    {
        PointerScene movable = makeScene(bar);
        movable.windowMovable = true;
        InputRouter moveRouter;
        actions = moveRouter.pointerDown(pressAt(px, py), movable);
        actions = moveRouter.pointerMove(moveTo(px + 5.0f, py), movable);
        CHECK(has(actions, InputActionType::BeginWindowMove));
        actions = moveRouter.pointerUp(releaseAt(px + 5.0f, py), movable);
        CHECK(!has(actions, InputActionType::ReorderTab));
    }

    // The close cross, plus and gear never reorder, even with the modifier
    // held. Their own action still fires (here as an immediate click because
    // the window is not movable).
    {
        CHECK(first.closeRect.w > 0);
        InputRouter closeRouter;
        down = pressAt(static_cast<float>(first.closeRect.x + 2),
                       static_cast<float>(first.closeRect.y + 2));
        down.mods = reorderMods;
        actions = closeRouter.pointerDown(down, scene);
        CHECK(has(actions, InputActionType::CloseTab));
        actions = closeRouter.pointerMove(
            moveTo(static_cast<float>(first.closeRect.x + 40),
                   static_cast<float>(first.closeRect.y + 2)),
            scene);
        actions = closeRouter.pointerUp(
            releaseAt(static_cast<float>(first.closeRect.x + 40),
                      static_cast<float>(first.closeRect.y + 2)),
            scene);
        CHECK(!has(actions, InputActionType::ReorderTab));

        InputRouter plusRouter;
        down = pressAt(static_cast<float>(bar.plusRect.x + 2),
                       static_cast<float>(bar.plusRect.y + 2));
        down.mods = reorderMods;
        actions = plusRouter.pointerDown(down, scene);
        CHECK(has(actions, InputActionType::NewTab));
        actions = plusRouter.pointerMove(
            moveTo(static_cast<float>(bar.plusRect.x + 40),
                   static_cast<float>(bar.plusRect.y + 2)),
            scene);
        actions = plusRouter.pointerUp(
            releaseAt(static_cast<float>(bar.plusRect.x + 40),
                      static_cast<float>(bar.plusRect.y + 2)),
            scene);
        CHECK(!has(actions, InputActionType::ReorderTab));

        InputRouter settingsRouter;
        down = pressAt(static_cast<float>(bar.gearRect.x + 2),
                       static_cast<float>(bar.gearRect.y + 2));
        down.mods = reorderMods;
        actions = settingsRouter.pointerDown(down, scene);
        CHECK(has(actions, InputActionType::OpenSettings));
        actions = settingsRouter.pointerMove(
            moveTo(static_cast<float>(bar.gearRect.x - 40),
                   static_cast<float>(bar.gearRect.y + 2)),
            scene);
        actions = settingsRouter.pointerUp(
            releaseAt(static_cast<float>(bar.gearRect.x - 40),
                      static_cast<float>(bar.gearRect.y + 2)),
            scene);
        CHECK(!has(actions, InputActionType::ReorderTab));
    }
}

void testHoverTransitions() {
    const TabBarOverlay bar = makeBar(900);
    const PointerScene scene = makeScene(bar);
    InputRouter router;

    InputActions actions = router.pointerMove(
        moveTo(static_cast<float>(bar.items[1].rect.x + 3),
               static_cast<float>(bar.items[1].rect.y + 3)),
        scene);
    CHECK(router.hoveredTabId() == bar.items[1].id);
    CHECK(has(actions, InputActionType::MarkDirty));
    CHECK(!has(actions, InputActionType::ForwardMouseMove));

    actions = router.pointerMove(
        moveTo(static_cast<float>(bar.plusRect.x + 2),
               static_cast<float>(bar.plusRect.y + 2)),
        scene);
    CHECK(router.hoverPlus());
    CHECK(router.hoveredTabId() == 0);
    CHECK(has(actions, InputActionType::MarkDirty));

    // Leaving the strip clears the hover and forwards the position.
    actions = router.pointerMove(moveTo(200.0f, 200.0f, 5, 6), scene);
    CHECK(!router.hoverPlus());
    CHECK(router.hoveredTabId() == 0);
    CHECK(has(actions, InputActionType::MarkDirty));
    const InputAction* forwarded =
        find(actions, InputActionType::ForwardMouseMove);
    CHECK(forwarded != nullptr);
    CHECK(forwarded != nullptr && forwarded->x == 5 && forwarded->y == 6);

    // While animating the strip has no hover targets and eats bar-area motion.
    InputRouter animating;
    const PointerScene animScene = makeScene(bar, true, false);
    actions = animating.pointerMove(
        moveTo(static_cast<float>(bar.items[0].rect.x + 3),
               static_cast<float>(bar.items[0].rect.y + 3)),
        animScene);
    CHECK(animating.hoveredTabId() == 0);
    CHECK(!has(actions, InputActionType::ForwardMouseMove));
}

void testDoubleClickCounting() {
    const TabBarOverlay bar = makeBar(900);
    const PointerScene scene = makeScene(bar);
    InputRouter router;

    PointerButtonInput down = pressAt(10.0f, 100.0f, kMouseLeft, 1000);
    down.cellX = 3;
    down.cellY = 4;
    InputActions actions = router.pointerDown(down, scene);
    const InputAction* start = find(actions, InputActionType::SelectionStart);
    CHECK(start != nullptr);
    CHECK(start != nullptr && start->clicks == 1);
    CHECK(has(actions, InputActionType::MarkDirty));

    PointerButtonInput up = releaseAt(10.0f, 100.0f);
    up.cellX = 3;
    up.cellY = 4;
    actions = router.pointerUp(up, scene);
    const InputAction* finish = find(actions, InputActionType::SelectionFinish);
    CHECK(finish != nullptr);
    CHECK(finish != nullptr && finish->updateEnd);
    CHECK(finish != nullptr && finish->clicks == 1);
    // A plain click on one cell selects nothing.
    CHECK(has(actions, InputActionType::ClearSelection));

    // Same cell inside the double-click window counts up.
    down = pressAt(10.0f, 100.0f, kMouseLeft, 1200);
    down.cellX = 3;
    down.cellY = 4;
    actions = router.pointerDown(down, scene);
    start = find(actions, InputActionType::SelectionStart);
    CHECK(start != nullptr && start->clicks == 2);

    // A word selection is fixed at the press: moving must reach the terminal
    // and the release must not extend it.
    actions = router.pointerMove(moveTo(40.0f, 100.0f, 7, 4), scene);
    CHECK(has(actions, InputActionType::ForwardMouseMove));
    CHECK(!has(actions, InputActionType::SelectionUpdate));
    up.cellX = 7;
    up.cellY = 4;
    actions = router.pointerUp(up, scene);
    finish = find(actions, InputActionType::SelectionFinish);
    CHECK(finish != nullptr);
    CHECK(finish != nullptr && !finish->updateEnd);
    CHECK(finish != nullptr && finish->clicks == 2);
    CHECK(!has(actions, InputActionType::ClearSelection));

    // Triple click, then the counter wraps back to one.
    down = pressAt(10.0f, 100.0f, kMouseLeft, 1300);
    down.cellX = 3;
    down.cellY = 4;
    actions = router.pointerDown(down, scene);
    start = find(actions, InputActionType::SelectionStart);
    CHECK(start != nullptr && start->clicks == 3);
    (void)router.pointerUp(up, scene);

    down = pressAt(10.0f, 100.0f, kMouseLeft, 1350);
    down.cellX = 3;
    down.cellY = 4;
    actions = router.pointerDown(down, scene);
    start = find(actions, InputActionType::SelectionStart);
    CHECK(start != nullptr && start->clicks == 1);

    // A different cell restarts the count.
    down = pressAt(10.0f, 100.0f, kMouseLeft, 1400);
    down.cellX = 8;
    down.cellY = 4;
    actions = router.pointerDown(down, scene);
    start = find(actions, InputActionType::SelectionStart);
    CHECK(start != nullptr && start->clicks == 1);

    // So does a slow second click.
    down = pressAt(10.0f, 100.0f, kMouseLeft, 3000);
    down.cellX = 3;
    down.cellY = 4;
    actions = router.pointerDown(down, scene);
    start = find(actions, InputActionType::SelectionStart);
    CHECK(start != nullptr && start->clicks == 1);
}

// A selection drag hands the app the raw pointer and whether it is above,
// below or inside the pane grid. The app pins the endpoint and owns the 50 ms
// auto-scroll; the router must not clamp the point into a cell.
void testSelectionDragRegion() {
    const TabBarOverlay bar = makeBar(900);
    PointerScene scene = makeScene(bar);
    scene.gridTop = 100;
    scene.gridBottom = 500;
    InputRouter router;

    PointerButtonInput down = pressAt(50.0f, 200.0f, kMouseLeft, 1000);
    down.cellX = 3;
    down.cellY = 4;
    InputActions actions = router.pointerDown(down, scene);
    CHECK(has(actions, InputActionType::SelectionStart));

    PointerMove above = moveTo(60.0f, 80.0f, 4, 0);
    actions = router.pointerMove(above, scene);
    const InputAction* update =
        find(actions, InputActionType::SelectionUpdate);
    CHECK(update != nullptr);
    CHECK(update != nullptr && update->region == GridRegion::Above);
    CHECK(update != nullptr && update->pointerX == 60.0f);
    CHECK(update != nullptr && update->pointerY == 80.0f);
    CHECK(update != nullptr && update->x == 4 && update->y == 0);
    CHECK(!has(actions, InputActionType::ForwardMouseMove));

    PointerMove below = moveTo(70.0f, 600.0f, 5, 9);
    actions = router.pointerMove(below, scene);
    update = find(actions, InputActionType::SelectionUpdate);
    CHECK(update != nullptr && update->region == GridRegion::Below);
    CHECK(update != nullptr && update->pointerY == 600.0f);

    PointerMove inside = moveTo(75.0f, 300.0f, 6, 5);
    actions = router.pointerMove(inside, scene);
    update = find(actions, InputActionType::SelectionUpdate);
    CHECK(update != nullptr && update->region == GridRegion::Inside);
    CHECK(update != nullptr && update->x == 6 && update->y == 5);

    // The release reports its own raw point/region so App can pin the final
    // endpoint before stopping the timer.
    PointerButtonInput up = releaseAt(75.0f, 700.0f);
    up.cellX = 6;
    up.cellY = 9;
    actions = router.pointerUp(up, scene);
    const InputAction* finish =
        find(actions, InputActionType::SelectionFinish);
    CHECK(finish != nullptr);
    CHECK(finish != nullptr && finish->updateEnd);
    CHECK(finish != nullptr && finish->region == GridRegion::Below);
    CHECK(finish != nullptr && finish->pointerY == 700.0f);
    CHECK(finish != nullptr && finish->x == 6 && finish->y == 9);
}

// Shift+arrow/Home/End extends the selection, but every other modifier keeps
// its existing owner and a user binding/ the search field still win.
void testKeyboardSelection() {
    InputBindings bindings;
    InputRouter router;

    auto press = [&](SDL_Keycode key, SDL_Keymod mods, bool searchOpen = false) {
        KeyInput in;
        in.key = key;
        in.mods = mods;
        return router.keyDown(in, bindings, 3, searchOpen);
    };

    for (const SDL_Keycode key : {SDLK_LEFT, SDLK_RIGHT, SDLK_UP, SDLK_DOWN,
                                  SDLK_HOME, SDLK_END}) {
        const InputActions actions = press(key, SDL_KMOD_SHIFT);
        const InputAction* action =
            find(actions, InputActionType::ExtendSelection);
        CHECK(action != nullptr);
        CHECK(action != nullptr && action->key == static_cast<uint32_t>(key));
        CHECK(!has(actions, InputActionType::ForwardKey));
    }

    // Cmd/Super and Alt keep their editing/pane ownership; Ctrl stays with
    // the shell too instead of starting a selection.
    for (const SDL_Keymod mods :
         {SDL_KMOD_GUI | SDL_KMOD_SHIFT, SDL_KMOD_ALT | SDL_KMOD_SHIFT,
          SDL_KMOD_CTRL | SDL_KMOD_SHIFT}) {
        const InputActions actions = press(SDLK_LEFT, mods);
        CHECK(!has(actions, InputActionType::ExtendSelection));
        CHECK(has(actions, InputActionType::ForwardKey));
    }
    InputActions actions = press(SDLK_LEFT, SDL_KMOD_NONE);
    CHECK(!has(actions, InputActionType::ExtendSelection));
    CHECK(has(actions, InputActionType::ForwardKey));

    // The search field consumes every key while it is open.
    actions = press(SDLK_LEFT, SDL_KMOD_SHIFT, true);
    CHECK(!has(actions, InputActionType::ExtendSelection));
    CHECK(has(actions, InputActionType::Consume));

    // An explicit binding on the same chord wins: Alt+Shift+Left stays the
    // pane resize default on Linux, and a user-bound Shift+Left is honored.
    bindings.resizePaneLeft =
        HotkeySpec{"alt+shift+left", SDLK_LEFT, kModAlt | kModShift};
    actions = press(SDLK_LEFT, SDL_KMOD_ALT | SDL_KMOD_SHIFT);
    CHECK(has(actions, InputActionType::ResizePaneLeft));
    CHECK(!has(actions, InputActionType::ExtendSelection));

    bindings.scrollUp = HotkeySpec{"shift+left", SDLK_LEFT, kModShift};
    actions = press(SDLK_LEFT, SDL_KMOD_SHIFT);
    CHECK(has(actions, InputActionType::ScrollUp));
    CHECK(!has(actions, InputActionType::ExtendSelection));
}

// Middle click is the fixed paste gesture on the grid. It never starts a
// selection, stays behind mouse reporting (Shift forces the local paste), and
// leaves the tab strip, the menu and the scrollbar to their existing owners.
void testMiddleClickPaste() {
    const TabBarOverlay bar = makeBar(900);
    PointerScene scene = makeScene(bar);
    InputRouter router;

    PointerButtonInput down = pressAt(300.0f, 200.0f, kMouseMiddle);
    down.cellX = 5;
    down.cellY = 3;
    InputActions actions = router.pointerDown(down, scene);
    CHECK(has(actions, InputActionType::PastePrimary));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    CHECK(!has(actions, InputActionType::SelectionStart));
    actions = router.pointerUp(
        releaseAt(300.0f, 200.0f, kMouseMiddle), scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // Mouse reporting: the application owns the middle button.
    PointerScene reporting = makeScene(bar);
    reporting.mouseReporting = true;
    InputRouter reported;
    actions = reported.pointerDown(down, reporting);
    const InputAction* forward =
        find(actions, InputActionType::ForwardMouseButton);
    CHECK(forward != nullptr);
    CHECK(forward != nullptr && forward->button == kMouseMiddle);
    CHECK(forward != nullptr && forward->down);
    CHECK(!has(actions, InputActionType::PastePrimary));
    actions = reported.pointerUp(
        releaseAt(300.0f, 200.0f, kMouseMiddle), reporting);
    forward = find(actions, InputActionType::ForwardMouseButton);
    CHECK(forward != nullptr && !forward->down);
    CHECK(!has(actions, InputActionType::Consume));

    // Shift forces the local paste even while the application reports mice,
    // and the matching release is swallowed with it.
    PointerButtonInput shiftDown = down;
    shiftDown.shift = true;
    shiftDown.mods = SDL_KMOD_SHIFT;
    actions = reported.pointerDown(shiftDown, reporting);
    CHECK(has(actions, InputActionType::PastePrimary));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    PointerButtonInput shiftUp =
        releaseAt(300.0f, 200.0f, kMouseMiddle);
    shiftUp.shift = true;
    shiftUp.mods = SDL_KMOD_SHIFT;
    actions = reported.pointerUp(shiftUp, reporting);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // The release follows the press, not the modifiers held at release time.
    // A forwarded press still gets its up when Shift goes down later...
    InputRouter shiftAfterPress;
    actions = shiftAfterPress.pointerDown(down, reporting);
    CHECK(find(actions, InputActionType::ForwardMouseButton) != nullptr);
    PointerButtonInput shiftedRelease =
        releaseAt(300.0f, 200.0f, kMouseMiddle);
    shiftedRelease.shift = true;
    shiftedRelease.mods = SDL_KMOD_SHIFT;
    actions = shiftAfterPress.pointerUp(shiftedRelease, reporting);
    forward = find(actions, InputActionType::ForwardMouseButton);
    CHECK(forward != nullptr && !forward->down);
    CHECK(!has(actions, InputActionType::Consume));

    // ...and a Shift-forced local paste swallows its release even if Shift is
    // released first.
    InputRouter shiftBeforePress;
    actions = shiftBeforePress.pointerDown(shiftDown, reporting);
    CHECK(has(actions, InputActionType::PastePrimary));
    actions = shiftBeforePress.pointerUp(
        releaseAt(300.0f, 200.0f, kMouseMiddle), reporting);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // Without reporting, Shift changes nothing: still a paste.
    InputRouter shifted;
    actions = shifted.pointerDown(shiftDown, scene);
    CHECK(has(actions, InputActionType::PastePrimary));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // The menu owns the pointer: a middle press neither pastes nor forwards.
    InputRouter menuRouter;
    (void)menuRouter.pointerDown(
        pressAt(300.0f, 200.0f, kMouseRight), scene);
    CHECK(menuRouter.menuOpen());
    actions = menuRouter.pointerDown(down, scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::PastePrimary));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    CHECK(menuRouter.menuOpen());

    // The tab strip is tab management, not the grid: a middle press on a tab
    // body closes that tab and never pastes.
    InputRouter stripRouter;
    actions = stripRouter.pointerDown(
        pressAt(60.0f, 10.0f, kMouseMiddle), scene);
    const InputAction* stripClose =
        find(actions, InputActionType::CloseTab);
    CHECK(stripClose != nullptr && stripClose->tabId == bar.items[0].id);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::PastePrimary));
    actions = stripRouter.pointerUp(
        releaseAt(60.0f, 10.0f, kMouseMiddle), scene);
    CHECK(has(actions, InputActionType::Consume));

    // The scrollbar is chrome: a middle press on it must not paste either.
    PointerScene chrome = makeScene(bar);
    chrome.scrollbar = computeScrollbar(Rect{880, 40, 8, 400}, 20, 100, 0);
    InputRouter chromeRouter;
    actions = chromeRouter.pointerDown(
        pressAt(884.0f, 100.0f, kMouseMiddle), chrome);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::PastePrimary));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    actions = chromeRouter.pointerUp(
        releaseAt(884.0f, 100.0f, kMouseMiddle), chrome);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
}

// Middle click on a tab body closes it. The close cross, the plus/gear
// controls and the empty strip are not tab bodies: a middle press there is
// only swallowed (and never becomes a grid paste).
void testTabBarMiddleClickCloses() {
    const TabBarOverlay bar = makeBar(900, 0, 0, 3);
    const PointerScene scene = makeScene(bar);

    const TabBarItem& second = bar.items[1];
    CHECK(!second.active && !second.showClose);
    const float bx = static_cast<float>(second.rect.x + 2);
    const float by = static_cast<float>(second.rect.y + 2);
    InputRouter router;
    InputActions actions =
        router.pointerDown(pressAt(bx, by, kMouseMiddle), scene);
    const InputAction* close = find(actions, InputActionType::CloseTab);
    CHECK(close != nullptr && close->tabId == second.id);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::PastePrimary));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    actions = router.pointerUp(releaseAt(bx, by, kMouseMiddle), scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::PastePrimary));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // A mouse-reporting application does not own the strip: the tab still
    // closes, and the press is never forwarded.
    PointerScene reporting = makeScene(bar);
    reporting.mouseReporting = true;
    InputRouter reportingRouter;
    actions = reportingRouter.pointerDown(
        pressAt(bx, by, kMouseMiddle), reporting);
    close = find(actions, InputActionType::CloseTab);
    CHECK(close != nullptr && close->tabId == second.id);
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    actions = reportingRouter.pointerUp(
        releaseAt(bx, by, kMouseMiddle), reporting);
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // The visible close cross keeps its existing meaning: a middle press
    // there is swallowed, never a second way to close.
    const TabBarItem& active = bar.items[0];
    CHECK(active.showClose && active.closeRect.w > 0);
    InputRouter crossRouter;
    actions = crossRouter.pointerDown(
        pressAt(static_cast<float>(active.closeRect.x + 2),
                static_cast<float>(active.closeRect.y + 2), kMouseMiddle),
        scene);
    CHECK(!has(actions, InputActionType::CloseTab));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::PastePrimary));

    // Plus and gear are controls, not tabs.
    if (bar.plusRect.w > 0) {
        InputRouter plusRouter;
        actions = plusRouter.pointerDown(
            pressAt(static_cast<float>(bar.plusRect.x + 2),
                    static_cast<float>(bar.plusRect.y + 2), kMouseMiddle),
            scene);
        CHECK(!has(actions, InputActionType::CloseTab));
        CHECK(!has(actions, InputActionType::NewTab));
        CHECK(has(actions, InputActionType::Consume));
    }
    if (bar.gearRect.w > 0) {
        InputRouter gearRouter;
        actions = gearRouter.pointerDown(
            pressAt(static_cast<float>(bar.gearRect.x + 2),
                    static_cast<float>(bar.gearRect.y + 2), kMouseMiddle),
            scene);
        CHECK(!has(actions, InputActionType::CloseTab));
        CHECK(!has(actions, InputActionType::OpenSettings));
        CHECK(has(actions, InputActionType::Consume));
    }

    // The empty part of the strip is not a tab either.
    InputRouter emptyRouter;
    actions = emptyRouter.pointerDown(
        pressAt(600.0f, 10.0f, kMouseMiddle), scene);
    CHECK(!has(actions, InputActionType::CloseTab));
    CHECK(!has(actions, InputActionType::PastePrimary));
    CHECK(has(actions, InputActionType::Consume));
}

// Shift+Insert is the fixed clipboard paste: it consumes the press (and its
// auto-repeat) and never reaches the shell. Search keeps the key, the menu
// closes first, and a user binding on the same chord wins.
void testShiftInsertPaste() {
    InputBindings bindings;
    InputRouter router;

    auto press = [&](SDL_Keycode key, SDL_Keymod mods, bool searchOpen = false,
                     bool repeat = false) {
        KeyInput in;
        in.key = key;
        in.mods = mods;
        in.repeat = repeat;
        return router.keyDown(in, bindings, 3, searchOpen);
    };

    InputActions actions = press(SDLK_INSERT, SDL_KMOD_SHIFT);
    CHECK(has(actions, InputActionType::Paste));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // Auto-repeat is swallowed but pastes once.
    actions = press(SDLK_INSERT, SDL_KMOD_SHIFT, false, true);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::Paste));

    // Plain Insert and the other modifier combinations keep their owners.
    actions = press(SDLK_INSERT, 0);
    CHECK(!has(actions, InputActionType::Paste));
    CHECK(has(actions, InputActionType::ForwardKey));
    actions = press(SDLK_INSERT, SDL_KMOD_CTRL | SDL_KMOD_SHIFT);
    CHECK(!has(actions, InputActionType::Paste));
    CHECK(has(actions, InputActionType::ForwardKey));
    actions = press(SDLK_INSERT, SDL_KMOD_SHIFT | SDL_KMOD_ALT);
    CHECK(!has(actions, InputActionType::Paste));
    CHECK(has(actions, InputActionType::ForwardKey));
    actions = press(SDLK_INSERT, SDL_KMOD_SHIFT | SDL_KMOD_GUI);
    CHECK(!has(actions, InputActionType::Paste));
    CHECK(has(actions, InputActionType::ForwardKey));

    // The search field owns the keyboard: the key is swallowed, not pasted.
    actions = press(SDLK_INSERT, SDL_KMOD_SHIFT, true);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::Paste));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // An open menu closes by the existing rule before the paste runs.
    const TabBarOverlay bar = makeBar(900);
    const PointerScene scene = makeScene(bar);
    InputRouter menuRouter;
    (void)menuRouter.pointerDown(
        pressAt(300.0f, 200.0f, kMouseRight), scene);
    CHECK(menuRouter.menuOpen());
    KeyInput insert;
    insert.key = SDLK_INSERT;
    insert.mods = SDL_KMOD_SHIFT;
    actions = menuRouter.keyDown(insert, bindings, 3);
    CHECK(has(actions, InputActionType::CloseContextMenu));
    CHECK(has(actions, InputActionType::Paste));
    CHECK(!menuRouter.menuOpen());

    // A user binding on the same chord is matched first.
    InputBindings custom;
    custom.newTab = HotkeySpec{"shift+insert", SDLK_INSERT, kModShift};
    InputRouter bound;
    actions = bound.keyDown(insert, custom, 3);
    CHECK(has(actions, InputActionType::NewTab));
    CHECK(!has(actions, InputActionType::Paste));
}

void testWheelOwnership() {
    const TabBarOverlay bar = makeBar(900);
    PointerScene scene = makeScene(bar);
    InputRouter router;

    WheelInput wheel;
    wheel.y = 10.0f;
    wheel.deltaY = 1.0f;
    InputActions actions = router.wheel(wheel, scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ScrollLines));
    // Two tabs fit: the strip keeps its old consume-only behaviour.
    CHECK(!has(actions, InputActionType::ScrollTabs));

    wheel.y = 200.0f;
    actions = router.wheel(wheel, scene);
    const InputAction* scroll = find(actions, InputActionType::ScrollLines);
    CHECK(scroll != nullptr);
    CHECK(scroll != nullptr && scroll->lines == 3);

    scene.mouseReporting = true;
    actions = router.wheel(wheel, scene);
    CHECK(has(actions, InputActionType::ForwardMouseWheel));

    scene.mouseReporting = false;
    scene.alternateScreen = true;
    actions = router.wheel(wheel, scene);
    CHECK(has(actions, InputActionType::AlternateScroll));

    // The wheel closes an open menu before it scrolls.
    InputRouter menuRouter;
    (void)menuRouter.pointerDown(pressAt(300.0f, 200.0f, kMouseRight), scene);
    CHECK(menuRouter.menuOpen());
    actions = menuRouter.wheel(wheel, scene);
    CHECK(has(actions, InputActionType::CloseContextMenu));
    CHECK(!menuRouter.menuOpen());
}

void testWheelScrollsTabs() {
    const std::vector<TabInfo> tabs = makeTabs(20);
    const TabBarOverlay bar =
        layoutTabBar(600, 30, 8, 18, tabs, 0, 0, false, false);
    PointerScene scene = makeScene(bar);
    InputRouter router;

    WheelInput wheel;
    wheel.y = 10.0f;
    wheel.deltaY = 1.0f;
    InputActions actions = router.wheel(wheel, scene);
    const InputAction* scroll = find(actions, InputActionType::ScrollTabs);
    CHECK(scroll != nullptr);
    // max(48, 3 columns of the 8 px cell) per notch.
    CHECK(scroll != nullptr && scroll->delta == 48);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ScrollLines));

    // Mid-row, the opposite notch moves the row back by the same step.
    const TabBarOverlay mid =
        layoutTabBar(600, 30, 8, 18, tabs, 0, 0, false, false, 100);
    CHECK(mid.scrollOffset == 100);
    scene.tabBar = &mid;
    wheel.deltaY = -1.0f;
    actions = router.wheel(wheel, scene);
    scroll = find(actions, InputActionType::ScrollTabs);
    CHECK(scroll != nullptr && scroll->delta == -48);

    // At the right end there is nothing left to scroll: consume only.
    const int viewportWidth = mid.viewRight - mid.viewLeft;
    const int maxScroll = mid.contentWidth - viewportWidth;
    const TabBarOverlay end = layoutTabBar(600, 30, 8, 18, tabs, 0, 0,
                                            false, false, maxScroll + 500);
    CHECK(end.scrollOffset == maxScroll);
    scene.tabBar = &end;
    wheel.deltaY = 1.0f;
    actions = router.wheel(wheel, scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ScrollTabs));

    // Outside the strip the wheel still scrolls the terminal.
    wheel.y = static_cast<float>(bar.height + 10);
    actions = router.wheel(wheel, scene);
    CHECK(has(actions, InputActionType::ScrollLines));
    CHECK(!has(actions, InputActionType::ScrollTabs));
}

void testMenuKeyDismiss() {
    const TabBarOverlay bar = makeBar(900);
    const PointerScene scene = makeScene(bar);
    InputBindings bindings;
    InputRouter router;

    (void)router.pointerDown(pressAt(300.0f, 200.0f, kMouseRight), scene);
    CHECK(router.menuOpen());

    KeyInput key;
    key.key = SDLK_A;
    InputActions actions = router.keyDown(key, bindings, 3);
    CHECK(has(actions, InputActionType::CloseContextMenu));
    CHECK(has(actions, InputActionType::ForwardKey));
    CHECK(!router.menuOpen());

    (void)router.pointerDown(pressAt(300.0f, 200.0f, kMouseRight), scene);
    key.key = SDLK_ESCAPE;
    key.escape = true;
    actions = router.keyDown(key, bindings, 3);
    CHECK(has(actions, InputActionType::CloseContextMenu));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));
    CHECK(!router.menuOpen());
}

void testSearchRouting() {
    InputBindings bindings;
    bindings.search = HotkeySpec{"super+f", SDLK_F, kModSuper};
    InputRouter router;

    KeyInput chord;
    chord.key = SDLK_F;
    chord.mods = SDL_KMOD_GUI;
    InputActions actions = router.keyDown(chord, bindings, 3);
    CHECK(has(actions, InputActionType::OpenSearch));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));
    CHECK(actions.size() == 2u);

    // Auto-repeat is swallowed but does not reopen the field.
    chord.repeat = true;
    actions = router.keyDown(chord, bindings, 3);
    CHECK(!has(actions, InputActionType::OpenSearch));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));
    CHECK(actions.size() == 1u);

    // No live session: there is nothing to search, and the chord must not
    // leak to a shell either.
    chord.repeat = false;
    actions = router.keyDown(chord, bindings, 0);
    CHECK(!has(actions, InputActionType::OpenSearch));
    CHECK(!has(actions, InputActionType::ForwardKey));

    // While the field is open it owns editing keys and nothing reaches the
    // terminal.
    KeyInput enter;
    enter.key = SDLK_RETURN;
    actions = router.keyDown(enter, bindings, 3, true);
    CHECK(has(actions, InputActionType::SearchNext));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));

    enter.mods = SDL_KMOD_SHIFT;
    actions = router.keyDown(enter, bindings, 3, true);
    CHECK(has(actions, InputActionType::SearchPrev));
    CHECK(!has(actions, InputActionType::ForwardKey));

    KeyInput backspace;
    backspace.key = SDLK_BACKSPACE;
    actions = router.keyDown(backspace, bindings, 3, true);
    CHECK(has(actions, InputActionType::SearchBackspace));
    CHECK(!has(actions, InputActionType::ForwardKey));
    // Held Backspace keeps deleting, like a text field.
    backspace.repeat = true;
    actions = router.keyDown(backspace, bindings, 3, true);
    CHECK(has(actions, InputActionType::SearchBackspace));

    KeyInput escape;
    escape.key = SDLK_ESCAPE;
    escape.escape = true;
    actions = router.keyDown(escape, bindings, 3, true);
    CHECK(has(actions, InputActionType::SearchClose));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));
    CHECK(actions.size() == 2u);

    // Unbound printable keys are consumed by the field, never forwarded.
    KeyInput letter;
    letter.key = SDLK_X;
    actions = router.keyDown(letter, bindings, 3, true);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardKey));
    CHECK(actions.size() == 1u);

    // The search chord toggles the field closed instead of reopening it.
    chord.mods = SDL_KMOD_GUI;
    actions = router.keyDown(chord, bindings, 3, true);
    CHECK(has(actions, InputActionType::SearchClose));
    CHECK(!has(actions, InputActionType::OpenSearch));
    CHECK(!has(actions, InputActionType::ForwardKey));
}

void testLinkOpenRouting() {
    const TabBarOverlay bar = makeBar(900);
    PointerScene scene = makeScene(bar);
    UrlSpan link;
    link.startCol = 2;
    link.endCol = 20;
    link.url = "https://example.com";
    scene.link = &link;

    PointerButtonInput down = pressAt(100.0f, 200.0f, kMouseLeft, 1000);
    down.cellX = 2;
    down.cellY = 3;
    down.mods = openLinkModifierMask();

    InputRouter router;
    InputActions actions = router.pointerDown(down, scene);
    const InputAction* open = find(actions, InputActionType::OpenUrl);
    CHECK(open != nullptr);
    CHECK(open != nullptr && open->url == "https://example.com");
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::SelectionStart));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // The matching release is consumed even after the pointer leaves the
    // link: no selection finish and no mouse-up for the application.
    PointerButtonInput up = releaseAt(400.0f, 300.0f);
    up.cellX = 40;
    up.cellY = 15;
    up.mods = openLinkModifierMask();
    actions = router.pointerUp(up, scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::SelectionFinish));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // A later release is routed normally: the link flag did not stick.
    up.mods = 0;
    actions = router.pointerUp(up, scene);
    CHECK(!has(actions, InputActionType::Consume));
    CHECK(has(actions, InputActionType::SelectionFinish));

    // A mouse-reporting application does not steal the open: neither the
    // modified press nor its release is forwarded.
    PointerScene reporting = makeScene(bar);
    reporting.mouseReporting = true;
    reporting.link = &link;
    InputRouter reported;
    actions = reported.pointerDown(down, reporting);
    open = find(actions, InputActionType::OpenUrl);
    CHECK(open != nullptr);
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    actions = reported.pointerUp(up, reporting);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // A plain click on a link still starts a selection.
    InputRouter plain;
    down.mods = 0;
    actions = plain.pointerDown(down, scene);
    CHECK(!has(actions, InputActionType::OpenUrl));
    CHECK(has(actions, InputActionType::SelectionStart));
    up.mods = 0;
    actions = plain.pointerUp(up, scene);
    CHECK(has(actions, InputActionType::SelectionFinish));

    // Shift+click keeps the routing it had before link opening existed: with
    // mouse reporting on, Shift bypasses the application and selects.
    InputRouter shifted;
    down.mods = SDL_KMOD_SHIFT;
    down.shift = true;
    actions = shifted.pointerDown(down, reporting);
    CHECK(!has(actions, InputActionType::OpenUrl));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    CHECK(has(actions, InputActionType::SelectionStart));
    up.mods = SDL_KMOD_SHIFT;
    up.shift = true;
    actions = shifted.pointerUp(up, reporting);
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // Shift also wins over Cmd/Ctrl: a shifted click never opens a link.
    InputRouter combined;
    down.mods = static_cast<uint16_t>(openLinkModifierMask() | SDL_KMOD_SHIFT);
    actions = combined.pointerDown(down, scene);
    CHECK(!has(actions, InputActionType::OpenUrl));
    CHECK(has(actions, InputActionType::SelectionStart));
    up.mods = down.mods;
    actions = combined.pointerUp(up, scene);
    CHECK(!has(actions, InputActionType::OpenUrl));

    // A modified click outside a link (or on an empty URL) is not an open.
    InputRouter outside;
    down.shift = false;
    down.mods = openLinkModifierMask();
    PointerScene noLink = makeScene(bar);
    actions = outside.pointerDown(down, noLink);
    CHECK(!has(actions, InputActionType::OpenUrl));
    CHECK(has(actions, InputActionType::SelectionStart));

    UrlSpan emptyLink;
    PointerScene emptyScene = makeScene(bar);
    emptyScene.link = &emptyLink;
    InputRouter emptyRouter;
    actions = emptyRouter.pointerDown(down, emptyScene);
    CHECK(!has(actions, InputActionType::OpenUrl));
    CHECK(has(actions, InputActionType::SelectionStart));
}

void testScrollbarOwnership() {
    const TabBarOverlay bar = makeBar(900);
    const ScrollbarMetrics metrics =
        computeScrollbar(Rect{880, 40, 8, 400}, 20, 100, 0);
    CHECK(metrics.visible());
    CHECK(metrics.maxOffset == 100);

    PointerScene scene = makeScene(bar);
    scene.scrollbar = metrics;
    InputRouter router;

    // A left press on the track starts a drag, jumps to the target offset and
    // consumes the press instead of starting a selection or reaching the app.
    PointerButtonInput down = pressAt(884.0f, 50.0f);
    down.cellX = 110;
    down.cellY = 0;
    InputActions actions = router.pointerDown(down, scene);
    const InputAction* drag = find(actions, InputActionType::ScrollbarDrag);
    CHECK(drag != nullptr);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(has(actions, InputActionType::MarkDirty));
    CHECK(!has(actions, InputActionType::SelectionStart));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    CHECK(router.scrollbarDragging());
    CHECK(drag != nullptr && drag->offset ==
          scrollOffsetForThumbY(metrics, 50 - metrics.thumb.h / 2));

    // Moving while dragging emits a new target offset and is never forwarded.
    PointerMove move = moveTo(884.0f, 300.0f, 110, 14);
    actions = router.pointerMove(move, scene);
    drag = find(actions, InputActionType::ScrollbarDrag);
    CHECK(drag != nullptr);
    CHECK(drag != nullptr && drag->offset ==
          scrollOffsetForThumbY(metrics, 300 - metrics.thumb.h / 2));
    CHECK(!has(actions, InputActionType::ForwardMouseMove));

    // Repeating the same position does not emit a duplicate drag action.
    actions = router.pointerMove(move, scene);
    CHECK(!has(actions, InputActionType::ScrollbarDrag));

    // The release is swallowed even far away from the bar (here: the strip).
    PointerButtonInput up = releaseAt(20.0f, 5.0f);
    up.cellX = 1;
    up.cellY = 0;
    actions = router.pointerUp(up, scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::SelectionFinish));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    CHECK(!router.scrollbarDragging());

    // Pressing the thumb keeps the grab point: the live view does not jump.
    InputRouter thumbRouter;
    PointerButtonInput thumbDown =
        pressAt(884.0f, static_cast<float>(metrics.thumb.y + 10));
    actions = thumbRouter.pointerDown(thumbDown, scene);
    drag = find(actions, InputActionType::ScrollbarDrag);
    CHECK(drag != nullptr && drag->offset == 0);
    CHECK(thumbRouter.scrollbarDragging());
    // Releasing over the bar leaves the hover unchanged; the repaint must
    // still be requested so the thumb does not keep its dragging style until
    // an unrelated frame (cursor_blink may be off).
    actions = thumbRouter.pointerUp(releaseAt(884.0f, 383.0f), scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(has(actions, InputActionType::MarkDirty));
    CHECK(!thumbRouter.scrollbarDragging());

    // Hover over the bar is UI feedback; leaving clears it and resumes motion
    // forwarding.
    InputRouter hover;
    actions = hover.pointerMove(moveTo(884.0f, 200.0f, 110, 9), scene);
    CHECK(hover.scrollbarHovered());
    CHECK(has(actions, InputActionType::MarkDirty));
    CHECK(!has(actions, InputActionType::ForwardMouseMove));
    actions = hover.pointerMove(moveTo(400.0f, 300.0f, 40, 14), scene);
    CHECK(!hover.scrollbarHovered());
    CHECK(has(actions, InputActionType::MarkDirty));
    CHECK(has(actions, InputActionType::ForwardMouseMove));

    // An external layout/state change drops a stale hover.
    (void)hover.pointerMove(moveTo(884.0f, 200.0f, 110, 9), scene);
    CHECK(hover.scrollbarHovered());
    hover.resetClickState();
    CHECK(!hover.scrollbarHovered());

    // A mouse-reporting application never receives a press or release on the
    // bar, left or right.
    PointerScene reporting = makeScene(bar);
    reporting.scrollbar = metrics;
    reporting.mouseReporting = true;
    InputRouter reported;
    actions = reported.pointerDown(pressAt(884.0f, 200.0f), reporting);
    CHECK(has(actions, InputActionType::ScrollbarDrag));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    actions = reported.pointerUp(releaseAt(884.0f, 200.0f), reporting);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    actions = reported.pointerDown(
        pressAt(884.0f, 200.0f, kMouseRight), reporting);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    CHECK(!reported.menuOpen());
    // Its release is swallowed even after the pointer left the bar.
    actions = reported.pointerUp(
        releaseAt(400.0f, 300.0f, kMouseRight), reporting);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // A plain grid click still selects even with the bar present.
    InputRouter grid;
    PointerButtonInput gridDown = pressAt(400.0f, 300.0f);
    gridDown.cellX = 40;
    gridDown.cellY = 14;
    actions = grid.pointerDown(gridDown, scene);
    CHECK(has(actions, InputActionType::SelectionStart));
    CHECK(!has(actions, InputActionType::ScrollbarDrag));

    // Without metrics (no history / alternate screen / animation) the same
    // point is ordinary terminal input again.
    PointerScene hidden = makeScene(bar);
    hidden.mouseReporting = true;
    InputRouter hiddenRouter;
    actions = hiddenRouter.pointerDown(pressAt(884.0f, 200.0f), hidden);
    CHECK(!has(actions, InputActionType::ScrollbarDrag));
    CHECK(has(actions, InputActionType::ForwardMouseButton));
}

// A rail in its own lane left of the scrollbar: 20 px lane at x=78 (the bar
// sits at x=100), 400 px tall, history depth 100. Three commands form a
// compact centred ladder (rows at y=225/235/245). Anchors cover the three
// jump regimes: oldest (full depth), middle, and a live-grid anchor past
// the history end (clamps to the live view).
MarkerRailOverlay makeRail() {
    const Rect track{78, 40, kRailWidthPx, 400};
    const std::vector<RailCommand> commands = {
        RailCommand{0, 1, true}, RailCommand{50, 0, true},
        RailCommand{150, 0, false}};
    MarkerRailOverlay rail = layoutMarkerRail(track, 40, commands);
    rail.historyLines = 100;
    CHECK(rail.visible());
    CHECK(rail.dashes.size() == 3);
    return rail;
}

void testRailHoverAndJumpOwnership() {
    const TabBarOverlay bar = makeBar(900);
    const MarkerRailOverlay rail = makeRail();
    // Fixed-pitch ladder: three rows, 10 px apart, centred in the track.
    CHECK(rail.dashes[0].rect.y == rail.frame.y + 1);
    CHECK(rail.dashes[1].rect.y == rail.dashes[0].rect.y + kRailPitchPx);
    CHECK(rail.dashes[2].rect.y == rail.dashes[1].rect.y + kRailPitchPx);

    PointerScene scene = makeScene(bar);
    scene.rail = &rail;
    // The scrollbar keeps its own column next to the lane; the scene carries
    // its metrics so the tests can prove the two never mix.
    scene.scrollbar = computeScrollbar(Rect{100, 40, 8, 400}, 20, 100, 0);
    InputRouter router;

    // Hover over the middle row: it highlights and the motion is chrome --
    // not forwarded to the terminal. The router reports the command index,
    // not the visible row slot, so a scroll cannot retarget the highlight.
    InputActions actions =
        router.pointerMove(moveTo(82.0f, 240.0f, 0, 10), scene);
    CHECK(router.railHoveredCommand() == 1);
    CHECK(has(actions, InputActionType::MarkDirty));
    CHECK(!has(actions, InputActionType::ForwardMouseMove));

    // The whole 10 px row is the hit target, not just the 2 px mark.
    actions = router.pointerMove(moveTo(80.0f, 236.0f, 1, 9), scene);
    CHECK(router.railHoveredCommand() == 1);

    // The 1 px frame padding above the first row is chrome with no row under
    // it: nothing highlights, motion is still not forwarded.
    actions = router.pointerMove(moveTo(82.0f, 224.0f, 0, 4), scene);
    CHECK(router.railHoveredCommand() == -1);
    CHECK(has(actions, InputActionType::MarkDirty));
    CHECK(!has(actions, InputActionType::ForwardMouseMove));

    // Leaving the hot zone resumes terminal motion forwarding (the track
    // above/below the centred ladder is terminal, not rail chrome).
    actions = router.pointerMove(moveTo(40.0f, 240.0f, 3, 10), scene);
    CHECK(router.railHoveredCommand() == -1);
    CHECK(has(actions, InputActionType::ForwardMouseMove));

    // A left press on a row emits the jump with the clamped target and
    // never starts a selection in the last column underneath.
    PointerButtonInput down = pressAt(82.0f, 240.0f);
    down.cellX = 0;
    down.cellY = 10;
    actions = router.pointerDown(down, scene);
    const InputAction* jump = find(actions, InputActionType::RailJump);
    CHECK(jump != nullptr && jump->offset == 50);  // 100 - anchor 50
    CHECK(has(actions, InputActionType::Consume));
    CHECK(has(actions, InputActionType::MarkDirty));
    CHECK(!has(actions, InputActionType::SelectionStart));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // The press owns its release even far off the rail.
    actions = router.pointerUp(releaseAt(40.0f, 240.0f), scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::SelectionFinish));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // The oldest anchor maps to the deepest offset, an anchor past the
    // history end (a live prompt) maps to the live view.
    InputRouter topRouter;
    actions = topRouter.pointerDown(pressAt(82.0f, 225.0f), scene);
    jump = find(actions, InputActionType::RailJump);
    CHECK(jump != nullptr && jump->offset == 100);
    actions = topRouter.pointerUp(releaseAt(82.0f, 225.0f), scene);
    CHECK(has(actions, InputActionType::Consume));

    InputRouter bottomRouter;
    actions = bottomRouter.pointerDown(pressAt(82.0f, 245.0f), scene);
    jump = find(actions, InputActionType::RailJump);
    CHECK(jump != nullptr && jump->offset == 0);
    actions = bottomRouter.pointerUp(releaseAt(82.0f, 245.0f), scene);
    CHECK(has(actions, InputActionType::Consume));

    // A press on the frame padding (chrome, no row) is still consumed: no
    // jump, no selection, no reach into the app -- and the scrollbar column
    // next door is untouched, so no drag starts from the lane.
    InputRouter trackRouter;
    actions = trackRouter.pointerDown(pressAt(82.0f, 224.0f), scene);
    CHECK(!has(actions, InputActionType::RailJump));
    CHECK(!has(actions, InputActionType::SelectionStart));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    CHECK(!has(actions, InputActionType::ScrollbarDrag));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!trackRouter.scrollbarDragging());
    actions = trackRouter.pointerUp(releaseAt(82.0f, 224.0f), scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::SelectionFinish));

    // A mouse-reporting application never sees a press or release on a dash,
    // whatever the button.
    PointerScene reporting = makeScene(bar);
    reporting.rail = &rail;
    reporting.scrollbar = scene.scrollbar;
    reporting.mouseReporting = true;
    InputRouter reported;
    actions = reported.pointerDown(pressAt(82.0f, 240.0f), reporting);
    CHECK(has(actions, InputActionType::RailJump));
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    actions = reported.pointerUp(releaseAt(40.0f, 240.0f), reporting);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    // The frame padding is lane chrome for every button.
    actions = reported.pointerDown(
        pressAt(92.0f, 224.0f, kMouseMiddle), reporting);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!reported.menuOpen());
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    actions = reported.pointerUp(
        releaseAt(92.0f, 224.0f, kMouseMiddle), reporting);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    actions = reported.pointerDown(
        pressAt(92.0f, 224.0f, kMouseRight), reporting);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!reported.menuOpen());
    CHECK(!has(actions, InputActionType::ForwardMouseButton));
    actions = reported.pointerUp(
        releaseAt(92.0f, 224.0f, kMouseRight), reporting);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ForwardMouseButton));

    // Right-click over the visible rail without mouse reporting behaves like
    // over the scrollbar: the inline menu opens and owns the pointer, so the
    // rail hover cannot stay painted underneath it.
    InputRouter menuRouter;
    (void)menuRouter.pointerMove(moveTo(82.0f, 240.0f, 0, 10), scene);
    CHECK(menuRouter.railHoveredCommand() == 1);
    actions =
        menuRouter.pointerDown(pressAt(82.0f, 240.0f, kMouseRight), scene);
    CHECK(menuRouter.menuOpen());
    CHECK(menuRouter.railHoveredCommand() == -1);
    CHECK(has(actions, InputActionType::Consume));
    (void)menuRouter.pointerUp(releaseAt(82.0f, 240.0f, kMouseRight), scene);

    // Invisible rail: identical inputs route exactly like before -- a press
    // on the scrollbar track drags, the grid press starts a selection.
    PointerScene bare = makeScene(bar);
    bare.scrollbar = scene.scrollbar;
    InputRouter hidden;
    actions = hidden.pointerDown(pressAt(104.0f, 120.0f), bare);
    CHECK(!has(actions, InputActionType::RailJump));
    CHECK(has(actions, InputActionType::ScrollbarDrag));
    CHECK(hidden.scrollbarDragging());
    (void)hidden.pointerUp(releaseAt(104.0f, 120.0f), bare);
    actions = hidden.pointerDown(pressAt(40.0f, 240.0f), bare);
    CHECK(has(actions, InputActionType::SelectionStart));
    CHECK(!has(actions, InputActionType::RailJump));
    (void)hidden.pointerUp(releaseAt(40.0f, 240.0f), bare);
}

void testRailWheelScrollsLadder() {
    const TabBarOverlay bar = makeBar(900);
    // A hundred commands overflow the frame: the wheel works the ladder
    // instead of the terminal or a mouse-reporting application.
    std::vector<RailCommand> commands;
    for (int i = 0; i < 100; ++i) {
        commands.push_back(RailCommand{i * 10, 0, true});
    }
    MarkerRailOverlay rail = layoutMarkerRail(
        Rect{78, 40, kRailWidthPx, 400}, 500, commands, 0);
    CHECK(rail.maxScrollPx > 0);
    PointerScene scene = makeScene(bar);
    scene.rail = &rail;
    InputRouter router;

    WheelInput wheel;
    wheel.x = 82.0f;
    wheel.y = static_cast<float>(rail.frame.y + 20);
    wheel.deltaY = 1.0f;
    InputActions actions = router.wheel(wheel, scene);
    const InputAction* scroll = find(actions, InputActionType::RailScroll);
    CHECK(scroll != nullptr);
    CHECK(scroll != nullptr && scroll->offset > rail.scrollPx);
    CHECK(scroll != nullptr && scroll->offset <= rail.maxScrollPx);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::ScrollLines));
    CHECK(!has(actions, InputActionType::ForwardMouseWheel));

    // A mouse-reporting application does not get a wheel aimed at the rail.
    scene.mouseReporting = true;
    actions = router.wheel(wheel, scene);
    CHECK(has(actions, InputActionType::RailScroll));
    CHECK(!has(actions, InputActionType::ForwardMouseWheel));
    scene.mouseReporting = false;

    // Outside the frame the old wheel routing is untouched.
    wheel.x = 40.0f;
    actions = router.wheel(wheel, scene);
    CHECK(!has(actions, InputActionType::RailScroll));
    CHECK(has(actions, InputActionType::ScrollLines));

    // At the end the rail still consumes the wheel, but there is nothing to
    // scroll; the terminal must not move underneath it.
    wheel.x = 82.0f;
    MarkerRailOverlay atEnd = layoutMarkerRail(
        Rect{78, 40, kRailWidthPx, 400}, 500, commands, 1000000);
    scene.rail = &atEnd;
    actions = router.wheel(wheel, scene);
    CHECK(has(actions, InputActionType::Consume));
    CHECK(!has(actions, InputActionType::RailScroll));
    CHECK(!has(actions, InputActionType::ScrollLines));
}

}  // namespace

int main() {
    testKeyRepeatAndFallthrough();
    testModifierKeysAreNotTerminalInput();
    testWindowBindings();
    testPaneBindings();
    testClearScreenBinding();
    testFontZoomBindings();
    testPaneZoomBinding();
    testTabIndexBindings();
    testTextInputSuppression();
    testMenuOwnershipAndSwallow();
    testTabBarPressRelease();
    testDragOwnsReleaseOverStrip();
    testCancelSelectionDrag();
    testTabCrossRules();
    testWindowMoveThreshold();
    testWindowMoveLostReleaseRecovers();
    testCompositorMoveHandoffRestoresHover();
    testDeferredTabClickFiresOnRelease();
    testTabBarDoubleClickZooms();
    testWindowMoveGate();
    testTabReorderDrag();
    testHoverTransitions();
    testDoubleClickCounting();
    testSelectionDragRegion();
    testKeyboardSelection();
    testMiddleClickPaste();
    testTabBarMiddleClickCloses();
    testShiftInsertPaste();
    testWheelOwnership();
    testWheelScrollsTabs();
    testMenuKeyDismiss();
    testSearchRouting();
    testLinkOpenRouting();
    testScrollbarOwnership();
    testRailHoverAndJumpOwnership();
    testRailWheelScrollsLadder();
    if (gFailures != 0) {
        std::fprintf(stderr, "%d input check(s) failed\n", gFailures);
        return 1;
    }
    std::printf("input: all checks passed\n");
    return 0;
}
