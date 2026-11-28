#include "app/InputRouter.h"

#include <SDL3/SDL_keycode.h>

#include <algorithm>
#include <cmath>
#include <utility>

#include "app/AppInput.h"
#include "core/Types.h"

namespace pt {
namespace {

InputAction& push(InputActions& actions, InputActionType type) {
    actions.push_back(InputAction{});
    actions.back().type = type;
    return actions.back();
}

// The bar is visible only when the thumb exists; the track is the full hit
// area so the 2 px visual inset does not shrink the click target.
bool scrollbarHit(const ScrollbarMetrics& metrics, float x, float y) {
    return metrics.visible() && metrics.track.w > 0 && metrics.track.h > 0 &&
           metrics.track.contains(static_cast<int>(x), static_cast<int>(y));
}

// SDL reports a Command/Control/Option/Shift press as an ordinary KEY_DOWN.
// A bare modifier is not terminal input; keyDown() drops it before the
// ForwardKey path can scroll and clear the selection.
bool isModifierKeycode(uint32_t key) {
    switch (key) {
        case SDLK_LSHIFT:
        case SDLK_RSHIFT:
        case SDLK_LCTRL:
        case SDLK_RCTRL:
        case SDLK_LALT:
        case SDLK_RALT:
        case SDLK_LGUI:
        case SDLK_RGUI:
            return true;
        default:
            return false;
    }
}

// Selection extension takes plain Shift plus a movement key. Every other
// modifier keeps its existing owner: Cmd/Super editing chords, Alt pane
// actions, and Ctrl combinations bound by the user or sent to the shell.
bool selectionExtendKey(uint32_t key) {
    switch (key) {
        case SDLK_LEFT:
        case SDLK_RIGHT:
        case SDLK_UP:
        case SDLK_DOWN:
        case SDLK_HOME:
        case SDLK_END:
            return true;
        default:
            return false;
    }
}

bool selectionExtendCombo(uint32_t key, uint16_t mods) {
    if (!selectionExtendKey(key)) return false;
    if ((mods & SDL_KMOD_SHIFT) == 0) return false;
    constexpr uint16_t kOtherModifiers =
        SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI;
    return (mods & kOtherModifiers) == 0;
}

// Raw pointer y -> the part of the grid it is over. An absent grid (top ==
// bottom) counts as inside so callers without pane geometry keep the old
// clamped-cell behaviour.
GridRegion pointerGridRegion(float y, const PointerScene& scene) {
    if (scene.gridBottom <= scene.gridTop) return GridRegion::Inside;
    if (y < static_cast<float>(scene.gridTop)) return GridRegion::Above;
    if (y >= static_cast<float>(scene.gridBottom)) return GridRegion::Below;
    return GridRegion::Inside;
}

// The fixed tab-number chord. Only the digit row counts, and no modifier
// beyond the platform's two may be held: Cmd+Shift+1 / Ctrl+Alt+1 are not
// tab switches. SDL reports the left/right modifier bits (LGUI/RGUI,
// LCTRL/RSHIFT, ...), so test membership in the combined masks rather than
// comparing the raw bit pattern.
int tabIndexForKey(uint32_t key, uint16_t mods) {
    const bool ctrl = (mods & SDL_KMOD_CTRL) != 0;
    const bool shift = (mods & SDL_KMOD_SHIFT) != 0;
    const bool alt = (mods & SDL_KMOD_ALT) != 0;
    const bool gui = (mods & SDL_KMOD_GUI) != 0;
#if defined(__APPLE__)
    if (!gui || ctrl || shift || alt) return -1;
#else
    if (!ctrl || !shift || gui || alt) return -1;
#endif
    if (key < SDLK_1 || key > SDLK_9) return -1;
    return static_cast<int>(key - SDLK_1);
}

// Menu rows are fixed, so one row index maps to exactly one action.
InputActionType menuActionType(int item) {
    switch (static_cast<MenuItem>(item)) {
        case MenuItem::Copy:
            return InputActionType::MenuCopy;
        case MenuItem::Paste:
            return InputActionType::MenuPaste;
        case MenuItem::NewTab:
            return InputActionType::MenuNewTab;
        case MenuItem::SplitRight:
            return InputActionType::MenuSplitRight;
        case MenuItem::SplitDown:
            return InputActionType::MenuSplitDown;
        case MenuItem::ClosePane:
            return InputActionType::MenuClosePane;
        case MenuItem::ClearScreen:
            return InputActionType::MenuClearScreen;
        case MenuItem::TogglePaneZoom:
            return InputActionType::MenuTogglePaneZoom;
        case MenuItem::Settings:
            return InputActionType::MenuSettings;
    }
    return InputActionType::None;
}

}  // namespace

uint16_t openLinkModifierMask() {
#if defined(__APPLE__)
    return SDL_KMOD_GUI;  // Cmd+click
#else
    return SDL_KMOD_CTRL;  // Ctrl+click
#endif
}

bool openLinkModifier(uint16_t mods) {
    return (mods & openLinkModifierMask()) != 0;
}

uint16_t tabIndexModifierMask() {
#if defined(__APPLE__)
    return SDL_KMOD_GUI;  // Cmd+1 .. Cmd+9
#else
    return SDL_KMOD_CTRL | SDL_KMOD_SHIFT;  // Ctrl+Shift+1 .. Ctrl+Shift+9
#endif
}

uint16_t tabReorderModifierMask() {
#if defined(__APPLE__)
    return SDL_KMOD_GUI;  // Cmd+drag
#else
    return SDL_KMOD_CTRL;  // Ctrl+drag
#endif
}

bool tabReorderModifier(uint16_t mods) {
    return (mods & tabReorderModifierMask()) != 0;
}

bool InputRouter::clearTabBarHover() {
    const bool changed = hoveredTabId_ != 0 || hoveredCloseId_ != 0 ||
                         hoverPlus_ || hoverGear_;
    hoveredTabId_ = 0;
    hoveredCloseId_ = 0;
    hoverPlus_ = false;
    hoverGear_ = false;
    return changed;
}

bool InputRouter::clearScrollbarHover() {
    const bool changed = scrollbarHovered_;
    scrollbarHovered_ = false;
    return changed;
}

bool InputRouter::clearRailHover() {
    const bool changed = railHoveredCommand_ != -1;
    railHoveredCommand_ = -1;
    return changed;
}

bool InputRouter::updateTabBarHover(const TabBarOverlay& bar, float x, float y,
                                    bool windowVisible) {
    // During the show/hide animation the strip is drawn in the logical
    // coordinate space and scaled to the window, so raw window points do not
    // map onto it. No hover feedback (and no clickable targets) until settled.
    if (!windowVisible || bar.height <= 0 || y < 0.0f ||
        y >= static_cast<float>(bar.height)) {
        return clearTabBarHover();
    }

    const TabBarHitResult hit = hitTestTabBar(bar, x, y);
    int tabId = 0;
    int closeId = 0;
    const bool plus = hit.kind == TabBarHit::Plus;
    const bool gear = hit.kind == TabBarHit::Gear;
    if (hit.kind == TabBarHit::Tab) tabId = hit.tabId;
    if (hit.kind == TabBarHit::Close) {
        tabId = hit.tabId;
        closeId = hit.tabId;
    }
    if (tabId == hoveredTabId_ && closeId == hoveredCloseId_ &&
        plus == hoverPlus_ && gear == hoverGear_) {
        return false;
    }
    hoveredTabId_ = tabId;
    hoveredCloseId_ = closeId;
    hoverPlus_ = plus;
    hoverGear_ = gear;
    return true;
}

bool InputRouter::tabBarDown(const PointerButtonInput& in,
                             const PointerScene& scene,
                             InputActions& actions) {
    const TabBarOverlay& bar = *scene.tabBar;
    if (bar.height <= 0) {
        // No strip to own the release: a flag left by an earlier press must
        // not swallow the next terminal mouse-up.
        tabBarPressConsumed_ = false;
        return false;
    }
    const bool inBar =
        in.y >= 0.0f && in.y < static_cast<float>(bar.height);
    // During the show/hide animation drawing and hit-testing use different
    // coordinate spaces (logical vs. window points). Swallow bar-area input so
    // a click cannot type into the grid or mutate a tab, and never leave a
    // press flag behind.
    if (!scene.windowVisible) return inBar;
    if (!inBar) {
        // A press outside the bar starts a terminal interaction; clear any
        // stale swallow left over from a press whose release was eaten (e.g.
        // by the settings panel).
        tabBarPressConsumed_ = false;
        return false;
    }

    tabBarPressConsumed_ = true;
    // Remember the hover state the user could see *before* the click: an idle
    // tab's cross only counts when it was already hovered, while the active
    // tab always paints its cross.
    const int closeIdBefore = hoveredCloseId_;
    if (updateTabBarHover(bar, in.x, in.y, true)) {
        push(actions, InputActionType::MarkDirty);
    }
    const TabBarHitResult hit = hitTestTabBar(bar, in.x, in.y);

    // Middle click on a tab body is the fixed close gesture. The close cross,
    // the plus/gear controls and the empty strip keep their existing meaning:
    // a middle press there is only swallowed, never closes a tab, and never
    // reaches the grid as a paste.
    if (in.button == kMouseMiddle) {
        if (hit.kind == TabBarHit::Tab && hit.tabId != 0) {
            push(actions, InputActionType::CloseTab).tabId = hit.tabId;
        }
        return true;
    }
    if (in.button != kMouseLeft) return true;

    // Double-click on the strip's title-bar area (the empty row or a tab
    // body, not its close cross and not the plus/gear controls) is the
    // standard window-zoom gesture. The first click still selects the tab;
    // the second one zooms instead of selecting again. Only click 2 counts:
    // a triple-click must not zoom and immediately unzoom.
    if (in.clicks == 2 &&
        (hit.kind == TabBarHit::Tab || hit.kind == TabBarHit::None)) {
        push(actions, InputActionType::ToggleWindowZoom);
        return true;
    }
    switch (hit.kind) {
        case TabBarHit::Gear:
            push(actions, InputActionType::OpenSettings);
            return true;
        case TabBarHit::Plus:
            push(actions, InputActionType::NewTab);
            return true;
        case TabBarHit::Close: {
            int activeId = 0;
            for (const TabBarItem& item : bar.items) {
                if (item.active) activeId = item.id;
            }
            if (tabBarClickCloses(hit.tabId, closeIdBefore, activeId)) {
                push(actions, InputActionType::CloseTab).tabId = hit.tabId;
            } else {
                // The cross was never painted (idle tab, no hover): the click
                // means "switch to this tab".
                push(actions, InputActionType::ActivateTab).tabId = hit.tabId;
            }
            return true;
        }
        case TabBarHit::Tab:
            // Cmd/Ctrl marks this press as a reorder candidate. The tab
            // action is held by pointerDown() until the release, so crossing
            // the threshold can turn it into a drag without activating first.
            if (tabReorderModifier(in.mods)) {
                reorderArmed_ = true;
                reorderSourceId_ = hit.tabId;
            }
            push(actions, InputActionType::ActivateTab).tabId = hit.tabId;
            return true;
        case TabBarHit::None:
            return true;  // empty strip: swallow, never type into the shell
    }
    std::unreachable();
}

// The destination slot of a drop is the tab under the pointer. A drop in the
// small gap between two tabs (or in the empty space past the last tab) snaps
// to the nearest tab, so releasing just off a label still reorders. Anything
// outside the scroll viewport -- the fixed icons, the side padding, or a
// pointer that left the strip -- is not a drop target.
int InputRouter::reorderTargetIndex(const TabBarOverlay& bar, float x,
                                    float y) const {
    if (bar.height <= 0 || y < 0.0f ||
        y >= static_cast<float>(bar.height)) {
        return -1;
    }
    const int px = static_cast<int>(x);
    if (px < bar.viewLeft || px >= bar.viewRight) return -1;

    int nearest = -1;
    int nearestDistance = 0;
    for (std::size_t i = 0; i < bar.items.size(); ++i) {
        const TabBarItem& item = bar.items[i];
        if (item.rect.w <= 0 || item.rect.h <= 0) continue;
        const int left = item.rect.x;
        const int right = item.rect.x + item.rect.w;
        if (px >= left && px < right) return static_cast<int>(i);
        const int distance = px < left ? left - px : px - right;
        if (nearest < 0 || distance < nearestDistance) {
            nearest = static_cast<int>(i);
            nearestDistance = distance;
        }
    }
    return nearest;
}

bool InputRouter::tabBarUp(const PointerButtonInput& in,
                           const PointerScene& scene) {
    const TabBarOverlay& bar = *scene.tabBar;
    if (bar.height <= 0) {
        tabBarPressConsumed_ = false;
        return false;
    }
    const bool inBar =
        in.y >= 0.0f && in.y < static_cast<float>(bar.height);
    if (!scene.windowVisible) {
        const bool swallow = tabBarPressConsumed_ || inBar;
        tabBarPressConsumed_ = false;
        return swallow;
    }
    // Release: swallow the up that belongs to a bar press even if the pointer
    // has wandered off the bar in the meantime.
    if (tabBarPressConsumed_) {
        tabBarPressConsumed_ = false;
        return true;
    }
    return inBar;
}

bool InputRouter::scrollbarDown(const PointerButtonInput& in,
                                const PointerScene& scene,
                                InputActions& actions) {
    if (!scene.scrollbar || !scrollbarHit(*scene.scrollbar, in.x, in.y)) {
        return false;
    }
    if (in.button != kMouseLeft) {
        // Chrome, not terminal input: a middle/extra press on the bar must not
        // reach a mouse-reporting application either.
        push(actions, InputActionType::Consume);
        return true;
    }

    const ScrollbarMetrics& metrics = *scene.scrollbar;
    const int py = static_cast<int>(in.y);
    const bool onThumb =
        metrics.thumb.contains(static_cast<int>(in.x), py);
    // Clicking the thumb keeps the grab point; clicking the track centres the
    // thumb on the pointer, so a track click jumps to that part of history.
    scrollbarGrab_ = onThumb ? py - metrics.thumb.y : metrics.thumb.h / 2;
    scrollbarDragging_ = true;
    scrollbarHovered_ = true;
    scrollbarDragOffset_ =
        scrollOffsetForThumbY(metrics, py - scrollbarGrab_);
    push(actions, InputActionType::ScrollbarDrag).offset =
        scrollbarDragOffset_;
    push(actions, InputActionType::Consume);
    push(actions, InputActionType::MarkDirty);
    return true;
}

bool InputRouter::scrollbarMove(const PointerMove& in,
                                const PointerScene& scene,
                                InputActions& actions) {
    if (!scrollbarDragging_) {
        if (!scene.scrollbar) {
            if (scrollbarHovered_) {
                scrollbarHovered_ = false;
                push(actions, InputActionType::MarkDirty);
            }
            return false;
        }
        const bool over = scrollbarHit(*scene.scrollbar, in.x, in.y);
        if (over != scrollbarHovered_) {
            scrollbarHovered_ = over;
            push(actions, InputActionType::MarkDirty);
        }
        // The bar is chrome: motion over it is not forwarded to the terminal.
        return over;
    }

    if (!scene.scrollbar) {
        // The bar vanished mid-drag (history cleared, alternate screen
        // entered): release the pointer so the next event routes normally.
        scrollbarDragging_ = false;
        scrollbarGrab_ = 0;
        if (scrollbarHovered_) {
            scrollbarHovered_ = false;
            push(actions, InputActionType::MarkDirty);
        }
        return true;
    }

    const int target = scrollOffsetForThumbY(
        *scene.scrollbar, static_cast<int>(in.y) - scrollbarGrab_);
    if (target != scrollbarDragOffset_) {
        scrollbarDragOffset_ = target;
        push(actions, InputActionType::ScrollbarDrag).offset = target;
        push(actions, InputActionType::MarkDirty);
    }
    return true;
}

bool InputRouter::railDown(const PointerButtonInput& in,
                           const PointerScene& scene, InputActions& actions) {
    if (!scene.rail || !scene.rail->visible()) return false;
    if (!railHotZone(*scene.rail).contains(static_cast<int>(in.x),
                                           static_cast<int>(in.y))) {
        return false;
    }
    // A click can arrive without a preceding motion at that position (the
    // window can appear under a stationary pointer), so the press refreshes
    // the hover itself. The identity is the command index, not the visible
    // row slot, so a later scroll keeps pointing at the same command.
    const int dash = railDashAt(*scene.rail, in.x, in.y);
    railHoveredCommand_ =
        dash == -1 ? -1 : scene.rail->dashes[static_cast<size_t>(dash)].index;
    railPressButton_ = in.button;
    if (in.button == kMouseLeft && dash != -1) {
        // The router maps the anchor to the scroll offset; setScrollOffset
        // clamps against the current history.
        const RailDash& hovered =
            scene.rail->dashes[static_cast<size_t>(dash)];
        push(actions, InputActionType::RailJump).offset =
            railJumpOffset(*scene.rail, hovered.anchorRow);
    }
    // Chrome, not terminal input: the press must not reach a mouse-reporting
    // application or start a selection either.
    push(actions, InputActionType::Consume);
    push(actions, InputActionType::MarkDirty);
    return true;
}

bool InputRouter::railMove(const PointerMove& in, const PointerScene& scene,
                           InputActions& actions) {
    if (!scene.rail || !scene.rail->visible()) {
        // The rail vanished under the pointer (alt screen, anchors gone):
        // drop the hover so it cannot stick and route motion normally.
        if (clearRailHover()) push(actions, InputActionType::MarkDirty);
        return false;
    }
    const bool over = railHotZone(*scene.rail).contains(
        static_cast<int>(in.x), static_cast<int>(in.y));
    const int dash = over ? railDashAt(*scene.rail, in.x, in.y) : -1;
    const int command =
        dash == -1 ? -1 : scene.rail->dashes[static_cast<size_t>(dash)].index;
    if (command != railHoveredCommand_) {
        railHoveredCommand_ = command;
        push(actions, InputActionType::MarkDirty);
    }
    // The rail is chrome: motion over it is not forwarded to the terminal,
    // whether or not a dash sits under the pointer. Off the hot zone the
    // grid underneath routes normally.
    return over;
}

InputActions InputRouter::pointerMove(const PointerMove& in,
                                      const PointerScene& scene) {
    InputActions actions;
    if (windowMoveStarted_) {
        // App owns the window from here; the strip must not start a hover,
        // selection or forwarding path mid-drag.
        push(actions, InputActionType::Consume);
        return actions;
    }
    if (reorderDragging_) {
        // A tab drag owns the pointer until the release. From here App only
        // reads the drop slot, so motion must not start a window move, a
        // selection or terminal input. Hover still follows so the tab under
        // the pointer is visible.
        if (scene.tabBar != nullptr &&
            updateTabBarHover(*scene.tabBar, in.x, in.y,
                              scene.windowVisible)) {
            push(actions, InputActionType::MarkDirty);
        }
        push(actions, InputActionType::Consume);
        return actions;
    }
    if (tabBarPressArmed_) {
        const float dx = in.x - tabBarPressX_;
        const float dy = in.y - tabBarPressY_;
        if (dx * dx + dy * dy >
            kWindowMoveThresholdPx * kWindowMoveThresholdPx) {
            tabBarPressArmed_ = false;
            pendingTabBarActions_.clear();
            if (reorderArmed_) {
                // The modifier means the drag reorders tabs, never moves the
                // window.
                reorderArmed_ = false;
                reorderDragging_ = true;
                push(actions, InputActionType::Consume);
            } else {
                windowMoveStarted_ = true;
                push(actions, InputActionType::BeginWindowMove);
                push(actions, InputActionType::MarkDirty);
            }
            return actions;
        }
        // Still a click candidate: hover follows the pointer, but the motion
        // never reaches the terminal while the press is held.
        if (scene.tabBar != nullptr &&
            updateTabBarHover(*scene.tabBar, in.x, in.y,
                              scene.windowVisible)) {
            push(actions, InputActionType::MarkDirty);
        }
        push(actions, InputActionType::Consume);
        return actions;
    }
    if (scene.tabBar != nullptr &&
        updateTabBarHover(*scene.tabBar, in.x, in.y, scene.windowVisible)) {
        push(actions, InputActionType::MarkDirty);
    }
    if (scene.tabBar != nullptr && scene.tabBar->height > 0 &&
        in.y < static_cast<float>(scene.tabBar->height)) {
        return actions;
    }
    if (!scene.hasTabs) return actions;
    if (menuOpen_) {
        layoutContextMenu(scene.menu);
        const int row = menuItemAt(in.x, in.y);
        // A disabled row is visible but not a hover target: the painter only
        // highlights a live row.
        const int item =
            menuItemEnabled(scene.menu.enabledMask, row) ? row : -1;
        if (item != menuHover_) {
            menuHover_ = item;
            push(actions, InputActionType::MenuHoverChanged).item = item;
            push(actions, InputActionType::MarkDirty);
        }
        return actions;
    }
    if (selDragging_) {
        // The drag keeps the raw window point: App decides the cell from the
        // drag pane's geometry and pins the endpoint to the near edge while
        // the pointer is above/below the grid and the autoscroll timer runs.
        const GridRegion region = pointerGridRegion(in.y, scene);
        if (in.x != dragX_ || in.y != dragY_ || region != dragRegion_) {
            dragX_ = in.x;
            dragY_ = in.y;
            dragRegion_ = region;
            InputAction& action =
                push(actions, InputActionType::SelectionUpdate);
            action.x = in.cellX;
            action.y = in.cellY;
            action.pointerX = in.x;
            action.pointerY = in.y;
            action.region = region;
            push(actions, InputActionType::MarkDirty);
        }
        return actions;
    }
    // Hover/drag ownership for the rail and the scrollbar comes after the
    // menu and the selection drag, and before the terminal: both are chrome,
    // so motion over them is never forwarded.
    if (railMove(in, scene, actions)) return actions;
    if (scrollbarMove(in, scene, actions)) return actions;
    InputAction& action = push(actions, InputActionType::ForwardMouseMove);
    action.x = in.cellX;
    action.y = in.cellY;
    action.mods = in.mods;
    return actions;
}

InputActions InputRouter::pointerDown(const PointerButtonInput& in,
                                      const PointerScene& scene) {
    InputActions actions;
    // A press while a reorder drag is live means the matching release was
    // lost (the window moved under the pointer, a grab was dropped). Abandon
    // the stale drag so the new interaction starts clean.
    if (in.down && (reorderArmed_ || reorderDragging_)) {
        reorderArmed_ = false;
        reorderDragging_ = false;
        reorderSourceId_ = 0;
        tabBarPressArmed_ = false;
        tabBarPressConsumed_ = false;
        pendingTabBarActions_.clear();
    }
    if (scene.tabBar != nullptr && !menuOpen_ && !selDragging_ &&
        tabBarDown(in, scene, actions)) {
        if (scene.windowVisible && in.button == kMouseLeft &&
            (scene.windowMovable || reorderArmed_)) {
            // Hold the tab action until the release: moving past the
            // threshold means the whole strip acts as the title bar, and a
            // modified press on a tab becomes a reorder drag instead.
            tabBarPressArmed_ = true;
            tabBarPressX_ = in.x;
            tabBarPressY_ = in.y;
            pendingTabBarActions_ = std::move(actions);
            actions.clear();
        }
        push(actions, InputActionType::Consume);
        push(actions, InputActionType::MarkDirty);
        return actions;
    }
    if (!scene.hasTabs) return actions;
    if (menuOpen_) layoutContextMenu(scene.menu);

    const bool reportMouse = scene.mouseReporting;
    if (in.button == kMouseRight) {
        // Right button: open the inline menu, unless the application owns the
        // mouse (then shift+right-click still opens it).
        if (reportMouse && !in.shift) {
            if (scene.rail &&
                railHotZone(*scene.rail).contains(static_cast<int>(in.x),
                                                  static_cast<int>(in.y))) {
                // The rail is chrome: never forward its press to the app.
                // The matching release is swallowed below even if it lands
                // off the rail.
                railPressButton_ = kMouseRight;
                push(actions, InputActionType::Consume);
                return actions;
            }
            if (scene.scrollbar &&
                scrollbarHit(*scene.scrollbar, in.x, in.y)) {
                // The bar is chrome: never forward its press to the app. The
                // matching release is swallowed below even if it lands off
                // the bar.
                scrollbarPressButton_ = kMouseRight;
                push(actions, InputActionType::Consume);
                return actions;
            }
            InputAction& action =
                push(actions, InputActionType::ForwardMouseButton);
            action.button = kMouseRight;
            action.down = true;
            action.mods = in.mods;
            return actions;
        }
        if (menuOpen_) {
            closeContextMenu();
            push(actions, InputActionType::CloseContextMenu);
            push(actions, InputActionType::Consume);
            push(actions, InputActionType::MarkDirty);
            return actions;
        }
        openContextMenuAt(in.x, in.y, scene.menu);
        InputAction& action = push(actions, InputActionType::OpenContextMenu);
        action.x = static_cast<int>(in.x);
        action.y = static_cast<int>(in.y);
        push(actions, InputActionType::Consume);
        push(actions, InputActionType::MarkDirty);
        return actions;
    }

    if (in.button == kMouseLeft) {
        // The context menu may overlap the strip; while it is open it owns the
        // click, otherwise a menu item drawn near the top would activate a tab.
        if (menuOpen_) {
            const int item = menuItemAt(in.x, in.y);
            if (item < 0) {
                // Outside the panel: the click dismisses it, like before.
                closeContextMenu();
                push(actions, InputActionType::CloseContextMenu);
            } else if (menuItemEnabled(scene.menu.enabledMask, item)) {
                closeContextMenu();
                push(actions, InputActionType::CloseContextMenu);
                const InputActionType type = menuActionType(item);
                if (type != InputActionType::None) push(actions, type);
            }
            // A disabled row does nothing and leaves the panel open so the
            // user can pick another one.
            menuClickConsumed_ = true;
            push(actions, InputActionType::Consume);
            push(actions, InputActionType::MarkDirty);
            return actions;
        }
        // The rail is its own column left of the scrollbar; a press anywhere
        // in the lane owns the pointer before the link/mouse/selection
        // branches below, and the scrollbar keeps its own column untouched.
        if (railDown(in, scene, actions)) return actions;
        if (scrollbarDown(in, scene, actions)) return actions;
        if (scene.link != nullptr && !scene.link->url.empty() &&
            !in.shift && openLinkModifier(in.mods)) {
            // Cmd+click (macOS) / Ctrl+click elsewhere opens the URL instead
            // of selecting or forwarding it. Shift keeps the old routing, and
            // the matching release is consumed below even if the pointer
            // wanders off the link.
            InputAction& action = push(actions, InputActionType::OpenUrl);
            action.url = scene.link->url;
            linkPressConsumed_ = true;
            push(actions, InputActionType::Consume);
            return actions;
        }
        if (reportMouse && !in.shift) {
            InputAction& action =
                push(actions, InputActionType::ForwardMouseButton);
            action.button = kMouseLeft;
            action.down = true;
            action.mods = in.mods;
            return actions;
        }

        const uint64_t now = in.timeMs;
        if (now - lastClickMs_ < 400 && in.cellX == lastClickX_ &&
            in.cellY == lastClickY_) {
            ++clickCount_;
            if (clickCount_ > 3) clickCount_ = 1;
        } else {
            clickCount_ = 1;
        }
        lastClickMs_ = now;
        lastClickX_ = in.cellX;
        lastClickY_ = in.cellY;
        // Only a single click drags. A word/line selection stays fixed at the
        // press, so its release must not extend it.
        selDragging_ = clickCount_ == 1;
        dragX_ = in.x;
        dragY_ = in.y;
        dragRegion_ = pointerGridRegion(in.y, scene);
        pressCellX_ = in.cellX;
        pressCellY_ = in.cellY;
        InputAction& action = push(actions, InputActionType::SelectionStart);
        action.x = in.cellX;
        action.y = in.cellY;
        action.clicks = clickCount_;
        push(actions, InputActionType::MarkDirty);
        return actions;
    }

    // Middle click on the grid is the fixed paste gesture. The rail/scrollbar
    // stay chrome, so neither may reach the clipboard. A mouse-reporting
    // application keeps the button unless Shift forces the local paste. An
    // open menu keeps its existing ownership: it suppresses the paste and
    // otherwise routes the button as before.
    if (in.button == kMouseMiddle) {
        if (scene.rail &&
            railHotZone(*scene.rail).contains(static_cast<int>(in.x),
                                              static_cast<int>(in.y))) {
            railPressButton_ = kMouseMiddle;
            middleForwarded_ = false;
            push(actions, InputActionType::Consume);
            return actions;
        }
        if (scene.scrollbar && scrollbarHit(*scene.scrollbar, in.x, in.y)) {
            scrollbarPressButton_ = kMouseMiddle;
            middleForwarded_ = false;
            push(actions, InputActionType::Consume);
            return actions;
        }
        if (reportMouse && !in.shift) {
            middleForwarded_ = true;
            InputAction& action =
                push(actions, InputActionType::ForwardMouseButton);
            action.button = kMouseMiddle;
            action.down = true;
            action.mods = in.mods;
            return actions;
        }
        middleForwarded_ = false;
        if (!menuOpen_) {
            push(actions, InputActionType::PastePrimary);
        }
        push(actions, InputActionType::Consume);
        return actions;
    }

    if (reportMouse) {
        if (scene.rail &&
            railHotZone(*scene.rail)
                .contains(static_cast<int>(in.x), static_cast<int>(in.y))) {
            // Extra press on the rail: chrome, never terminal input.
            railPressButton_ = in.button;
            push(actions, InputActionType::Consume);
            return actions;
        }
        if (scene.scrollbar && scrollbarHit(*scene.scrollbar, in.x, in.y)) {
            // Extra press on the bar: chrome, never terminal input.
            scrollbarPressButton_ = in.button;
            push(actions, InputActionType::Consume);
            return actions;
        }
        InputAction& action =
            push(actions, InputActionType::ForwardMouseButton);
        action.button = in.button;
        action.down = true;
        action.mods = in.mods;
    } else {
        push(actions, InputActionType::Consume);
    }
    return actions;
}

InputActions InputRouter::pointerUp(const PointerButtonInput& in,
                                    const PointerScene& scene) {
    InputActions actions;
    // A drag that crossed the threshold belongs to the window move; the press
    // that started it must not also fire its tab action.
    if (windowMoveStarted_ && in.button == kMouseLeft) {
        windowMoveStarted_ = false;
        tabBarPressConsumed_ = false;
        pendingTabBarActions_.clear();
        push(actions, InputActionType::Consume);
        return actions;
    }
    // The release of a tab drag turns the pointer position into a destination
    // slot. Dropping on the source position (or outside the strip) is a
    // no-op; the drag never also activates the tab.
    if (reorderDragging_ && in.button == kMouseLeft) {
        reorderDragging_ = false;
        tabBarPressArmed_ = false;
        tabBarPressConsumed_ = false;
        pendingTabBarActions_.clear();
        const int sourceId = reorderSourceId_;
        reorderSourceId_ = 0;
        int source = -1;
        int target = -1;
        if (sourceId != 0 && scene.windowVisible &&
            scene.tabBar != nullptr) {
            const TabBarOverlay& bar = *scene.tabBar;
            for (std::size_t i = 0; i < bar.items.size(); ++i) {
                if (bar.items[i].id == sourceId) {
                    source = static_cast<int>(i);
                    break;
                }
            }
            target = reorderTargetIndex(bar, in.x, in.y);
        }
        if (source >= 0 && target >= 0 && target != source) {
            InputAction& action = push(actions, InputActionType::ReorderTab);
            action.tabId = sourceId;
            action.index = target;
        }
        push(actions, InputActionType::Consume);
        return actions;
    }
    // A short press on the strip fires the action that was held back on the
    // press. A drag never reaches this branch.
    if (tabBarPressArmed_ && in.button == kMouseLeft) {
        tabBarPressArmed_ = false;
        tabBarPressConsumed_ = false;
        reorderArmed_ = false;
        reorderSourceId_ = 0;
        actions = std::move(pendingTabBarActions_);
        pendingTabBarActions_.clear();
        push(actions, InputActionType::Consume);
        return actions;
    }
    // The release that belongs to a Cmd/Ctrl+click on a link is consumed even
    // if the pointer left the link (or the grid) before letting go.
    if (in.button == kMouseLeft && linkPressConsumed_) {
        linkPressConsumed_ = false;
        push(actions, InputActionType::Consume);
        return actions;
    }
    // A scrollbar drag owns its release even when the pointer left the bar or
    // landed on the tab strip; otherwise the drag would stay stuck.
    if (in.button == kMouseLeft && scrollbarDragging_) {
        scrollbarDragging_ = false;
        scrollbarGrab_ = 0;
        scrollbarHovered_ =
            scene.scrollbar && scrollbarHit(*scene.scrollbar, in.x, in.y);
        push(actions, InputActionType::Consume);
        // Repaint unconditionally: the thumb's dragging style must not survive
        // the release while cursor_blink is off (no other timer forces a
        // frame). This is cheap and also covers a hover that did not change.
        push(actions, InputActionType::MarkDirty);
        return actions;
    }
    // A non-left press consumed on the bar owns its release even off the bar,
    // so a mouse-reporting application never receives a lone mouse-up.
    if (scrollbarPressButton_ != 0 && in.button == scrollbarPressButton_) {
        scrollbarPressButton_ = 0;
        push(actions, InputActionType::Consume);
        return actions;
    }
    // A press consumed on the rail (any button) owns its release even off the
    // rail: the click belongs to the chrome, not to the grid underneath.
    if (railPressButton_ != 0 && in.button == railPressButton_) {
        railPressButton_ = 0;
        push(actions, InputActionType::Consume);
        return actions;
    }
    // An active selection drag owns its release even over the strip: letting
    // the strip swallow it would leave the drag stuck.
    if (scene.tabBar != nullptr && !menuOpen_ && !selDragging_ &&
        tabBarUp(in, scene)) {
        push(actions, InputActionType::Consume);
        return actions;
    }
    if (!scene.hasTabs) return actions;
    if (menuOpen_) layoutContextMenu(scene.menu);

    const bool reportMouse = scene.mouseReporting;
    if (in.button == kMouseRight) {
        if (reportMouse && !in.shift) {
            InputAction& action =
                push(actions, InputActionType::ForwardMouseButton);
            action.button = kMouseRight;
            action.down = false;
            action.mods = in.mods;
        } else {
            push(actions, InputActionType::Consume);
        }
        return actions;
    }

    if (in.button == kMouseLeft) {
        if (menuClickConsumed_) {
            menuClickConsumed_ = false;
            push(actions, InputActionType::Consume);
            return actions;
        }
        if (reportMouse && !in.shift) {
            InputAction& action =
                push(actions, InputActionType::ForwardMouseButton);
            action.button = kMouseLeft;
            action.down = false;
            action.mods = in.mods;
            return actions;
        }

        const bool wasDragging = selDragging_;
        selDragging_ = false;
        InputAction& action = push(actions, InputActionType::SelectionFinish);
        action.x = in.cellX;
        action.y = in.cellY;
        action.pointerX = in.x;
        action.pointerY = in.y;
        action.region = pointerGridRegion(in.y, scene);
        action.clicks = clickCount_;
        action.updateEnd = wasDragging;
        if (wasDragging && clickCount_ == 1 && in.cellX == pressCellX_ &&
            in.cellY == pressCellY_) {
            // A plain click on a single cell selects nothing.
            push(actions, InputActionType::ClearSelection);
        }
        push(actions, InputActionType::MarkDirty);
        return actions;
    }

    // The middle release follows its press, not the modifiers held now: Shift
    // may have been released first. A forwarded press always gets its up; a
    // local paste consumes both halves.
    if (in.button == kMouseMiddle) {
        if (middleForwarded_) {
            InputAction& action =
                push(actions, InputActionType::ForwardMouseButton);
            action.button = kMouseMiddle;
            action.down = false;
            action.mods = in.mods;
        } else {
            push(actions, InputActionType::Consume);
        }
        middleForwarded_ = false;
        return actions;
    }

    if (reportMouse) {
        InputAction& action =
            push(actions, InputActionType::ForwardMouseButton);
        action.button = in.button;
        action.down = false;
        action.mods = in.mods;
    } else {
        push(actions, InputActionType::Consume);
    }
    return actions;
}

InputActions InputRouter::wheel(const WheelInput& in,
                                const PointerScene& scene) {
    InputActions actions;
    if (scene.tabBar != nullptr && scene.tabBar->height > 0 &&
        in.y < static_cast<float>(scene.tabBar->height)) {
        const TabBarOverlay& bar = *scene.tabBar;
        push(actions, InputActionType::Consume);
        // A row that fits has nothing to scroll: keep the old consume-only
        // behaviour. Otherwise the wheel scrolls the row horizontally.
        const int viewportWidth = std::max(0, bar.viewRight - bar.viewLeft);
        const int maxScroll = std::max(0, bar.contentWidth - viewportWidth);
        if (maxScroll <= 0 || in.deltaY == 0.0f) return actions;

        int steps = static_cast<int>(std::lround(in.deltaY));
        if (steps == 0) steps = in.deltaY > 0.0f ? 1 : -1;
        // One notch moves a few columns: enough to reach the next tab without
        // overshooting a short row.
        const int step = std::max(48, 3 * std::max(1, scene.menu.cellWidth));
        const int target =
            std::clamp(bar.scrollOffset + steps * step, 0, maxScroll);
        if (target != bar.scrollOffset) {
            InputAction& action = push(actions, InputActionType::ScrollTabs);
            action.delta = target - bar.scrollOffset;
        }
        return actions;
    }
    if (!scene.hasTabs) return actions;
    if (menuOpen_) {
        closeContextMenu();
        push(actions, InputActionType::CloseContextMenu);
        push(actions, InputActionType::MarkDirty);
    }
    if (in.deltaY == 0.0f) return actions;

    int steps = static_cast<int>(std::lround(in.deltaY));
    if (steps == 0) steps = in.deltaY > 0.0f ? 1 : -1;

    // Marker rail: while the pointer works the centred ladder frame, the
    // wheel scrolls the list, not the terminal underneath. The branch sits
    // before mouse reporting and alternate scroll so a full-screen or
    // mouse-aware application never receives a wheel aimed at the rail, and
    // it consumes even at the ends.
    if (scene.rail != nullptr && scene.rail->visible() &&
        railHotZone(*scene.rail).contains(static_cast<int>(in.x),
                                          static_cast<int>(in.y))) {
        push(actions, InputActionType::Consume);
        if (scene.rail->maxScrollPx > 0) {
            // One notch moves three rows: enough to browse without losing
            // the active mark's neighbourhood.
            const int target = std::clamp(
                scene.rail->scrollPx + steps * 3 * kRailPitchPx, 0,
                scene.rail->maxScrollPx);
            if (target != scene.rail->scrollPx) {
                push(actions, InputActionType::RailScroll).offset = target;
                push(actions, InputActionType::MarkDirty);
            }
        }
        return actions;
    }

    if (scene.mouseReporting && !in.shift) {
        InputAction& action =
            push(actions, InputActionType::ForwardMouseWheel);
        action.steps = steps;
        action.mods = in.mods;
        return actions;
    }
    // Full-screen applications own the alternate screen: with no mouse
    // reporting, the wheel becomes Up/Down, like xterm's alternate scroll.
    if (scene.alternateScreen && !in.shift) {
        push(actions, InputActionType::AlternateScroll).steps = steps;
        return actions;
    }
    push(actions, InputActionType::ScrollLines).lines = steps * 3;
    return actions;
}

InputActions InputRouter::keyDown(const KeyInput& in,
                                  const InputBindings& bindings,
                                  std::size_t tabCount, bool searchOpen) {
    InputActions actions;
    // The search field owns the keyboard while it is open: it must never leak
    // a key to the shell. Text itself arrives through SDL_EVENT_TEXT_INPUT,
    // which App appends to the query; here only the editing chords matter.
    if (searchOpen) {
        const bool chord = hotkeyMatches(bindings.search, in.key, in.mods);
        if (chord || in.key == SDLK_ESCAPE) {
            push(actions, InputActionType::Consume);
            if (bindingAllowed(in.repeat)) {
                push(actions, InputActionType::SearchClose);
            }
            return actions;
        }
        if (in.key == SDLK_RETURN || in.key == SDLK_RETURN2 ||
            in.key == SDLK_KP_ENTER) {
            push(actions, InputActionType::Consume);
            if (bindingAllowed(in.repeat)) {
                push(actions,
                     (in.mods & SDL_KMOD_SHIFT) ? InputActionType::SearchPrev
                                                : InputActionType::SearchNext);
            }
            return actions;
        }
        if (in.key == SDLK_BACKSPACE || in.key == SDLK_KP_BACKSPACE) {
            push(actions, InputActionType::Consume);
            // Auto-repeat deletes one codepoint per event, like a text field.
            push(actions, InputActionType::SearchBackspace);
            return actions;
        }
        push(actions, InputActionType::Consume);
        return actions;
    }

    // Any key dismisses the menu first; Escape is swallowed, everything else
    // continues to the terminal.
    if (menuOpen_) {
        closeContextMenu();
        push(actions, InputActionType::CloseContextMenu);
        push(actions, InputActionType::MarkDirty);
        if (in.escape) {
            push(actions, InputActionType::Consume);
            return actions;
        }
    }

    // A modifier on its own says nothing to the shell. Dropping it here keeps
    // it out of ForwardKey, which scrolls to the live screen and clears the
    // selection: otherwise the Command half of Cmd+C destroys the range the
    // chord is about to copy (and a chord cannot copy from history while the
    // viewport is scrolled back). The chord's own key still arrives as a
    // separate event with this modifier in `mods`.
    if (isModifierKeycode(in.key)) return actions;

    // Bindings are edge-triggered, decided by the two helpers in AppInput.h:
    // bindingConsumed() swallows every matched chord (press and auto-repeat)
    // while bindingAllowed() fires the action on the physical press only.
    // A repeat is therefore consumed but does not re-run the action, so
    // holding copy or Ctrl-Tab cannot send control bytes to the shell. Keys
    // that match no binding keep their normal terminal repeat.
    auto tryBinding = [&](const HotkeySpec& spec, InputActionType type,
                          bool repeatable = false) {
        const bool matched = hotkeyMatches(spec, in.key, in.mods);
        if (!bindingConsumed(matched, in.repeat)) return false;
        // The keycode marks this Consume as a binding match: App uses it to
        // swallow the composed TEXT_INPUT macOS emits for Option chords.
        InputAction& consume = push(actions, InputActionType::Consume);
        consume.key = in.key;
        consume.mods = in.mods;
        if (repeatable || bindingAllowed(in.repeat)) push(actions, type);
        return true;
    };

    if (tryBinding(bindings.settings, InputActionType::OpenSettings)) {
        return actions;
    }
    if (tryBinding(bindings.newTab, InputActionType::NewTab)) return actions;
    if (tryBinding(bindings.closeTab, InputActionType::CloseTab)) {
        return actions;
    }
    if (tryBinding(bindings.nextTab, InputActionType::NextTab)) {
        return actions;
    }
    if (tryBinding(bindings.prevTab, InputActionType::PrevTab)) {
        return actions;
    }
    // Window management. These are ordinary edge-triggered actions: holding
    // the chord does not zoom/hide/quit repeatedly.
    if (tryBinding(bindings.toggleZoom, InputActionType::ToggleWindowZoom)) {
        return actions;
    }
    if (tryBinding(bindings.minimizeWindow, InputActionType::HideWindow)) {
        return actions;
    }
    if (tryBinding(bindings.hideWindow, InputActionType::HideWindow)) {
        return actions;
    }
    if (tryBinding(bindings.quitApp, InputActionType::QuitApp)) return actions;
    // Pane actions. Split/focus fire once per press; resize repeats so holding
    // the arrow keeps moving the divider. A repeat is still consumed, so the
    // chord never leaks bytes to the shell.
    if (tryBinding(bindings.splitVertical, InputActionType::SplitVertical)) {
        return actions;
    }
    if (tryBinding(bindings.splitHorizontal,
                   InputActionType::SplitHorizontal)) {
        return actions;
    }
    if (tryBinding(bindings.focusPaneLeft, InputActionType::FocusPaneLeft)) {
        return actions;
    }
    if (tryBinding(bindings.focusPaneRight, InputActionType::FocusPaneRight)) {
        return actions;
    }
    if (tryBinding(bindings.focusPaneUp, InputActionType::FocusPaneUp)) {
        return actions;
    }
    if (tryBinding(bindings.focusPaneDown, InputActionType::FocusPaneDown)) {
        return actions;
    }
    if (tryBinding(bindings.resizePaneLeft, InputActionType::ResizePaneLeft,
                   true)) {
        return actions;
    }
    if (tryBinding(bindings.resizePaneRight, InputActionType::ResizePaneRight,
                   true)) {
        return actions;
    }
    if (tryBinding(bindings.resizePaneUp, InputActionType::ResizePaneUp,
                   true)) {
        return actions;
    }
    if (tryBinding(bindings.resizePaneDown, InputActionType::ResizePaneDown,
                   true)) {
        return actions;
    }
    // Pane zoom is edge-triggered: holding the chord must not flip the layout
    // back and forth. Like the other pane actions it is matched before the
    // tabCount check; App ignores it with no active tab.
    if (tryBinding(bindings.togglePaneZoom,
                   InputActionType::TogglePaneZoom)) {
        return actions;
    }
    // Font zoom is window chrome, not terminal input: it stays available with
    // no live session. It is edge-triggered, so holding the chord cannot run
    // the size through the whole range.
    if (tryBinding(bindings.fontZoomIn, InputActionType::FontZoomIn)) {
        return actions;
    }
    if (tryBinding(bindings.fontZoomOut, InputActionType::FontZoomOut)) {
        return actions;
    }
    if (tryBinding(bindings.fontZoomReset, InputActionType::FontZoomReset)) {
        return actions;
    }
    if (tabCount == 0) return actions;
    if (tryBinding(bindings.search, InputActionType::OpenSearch)) {
        return actions;
    }
    if (tryBinding(bindings.copy, InputActionType::Copy)) return actions;
    if (tryBinding(bindings.paste, InputActionType::Paste)) return actions;
    if (tryBinding(bindings.scrollUp, InputActionType::ScrollUp)) {
        return actions;
    }
    if (tryBinding(bindings.scrollDown, InputActionType::ScrollDown)) {
        return actions;
    }
    if (tryBinding(bindings.scrollTop, InputActionType::ScrollTop)) {
        return actions;
    }
    if (tryBinding(bindings.scrollBottom, InputActionType::ScrollBottom)) {
        return actions;
    }
    if (tryBinding(bindings.pageUp, InputActionType::PageUp)) {
        return actions;
    }
    if (tryBinding(bindings.pageDown, InputActionType::PageDown)) {
        return actions;
    }
    if (tryBinding(bindings.clearScreen, InputActionType::ClearScreen)) {
        return actions;
    }

    // Shift+Insert is the fixed clipboard-paste convention. It sits after
    // every configurable binding so a user chord on the same keys wins, and
    // requires Shift with no Ctrl/Alt/GUI so the other combinations keep
    // their existing owners. Auto-repeat is consumed but pastes once.
    constexpr uint16_t kPasteInsertOtherModifiers =
        SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI;
    if (in.key == SDLK_INSERT && (in.mods & SDL_KMOD_SHIFT) != 0 &&
        (in.mods & kPasteInsertOtherModifiers) == 0) {
        push(actions, InputActionType::Consume);
        if (bindingAllowed(in.repeat)) {
            push(actions, InputActionType::Paste);
        }
        return actions;
    }

    // Fixed tab-number chords. They come after every configurable binding so
    // a user chord on the same keys wins, and after the search/menu owners.
    // The chord is always swallowed; an index past the last tab does nothing.
    const int tabIndex = tabIndexForKey(in.key, in.mods);
    if (tabIndex >= 0) {
        InputAction& consume = push(actions, InputActionType::Consume);
        consume.key = in.key;
        consume.mods = in.mods;
        if (bindingAllowed(in.repeat) &&
            static_cast<std::size_t>(tabIndex) < tabCount) {
            push(actions, InputActionType::ActivateTabIndex).index = tabIndex;
        }
        return actions;
    }

    // Plain Shift+arrow/Home/End extends the selection. This sits after every
    // binding so a user-defined chord keeps winning, and after search/menu
    // ownership. Cmd/Super, Alt and Ctrl combinations fall through to their
    // existing owners instead of selecting.
    if (selectionExtendCombo(in.key, in.mods)) {
        InputAction& expand =
            push(actions, InputActionType::ExtendSelection);
        expand.key = in.key;
        expand.mods = in.mods;
        return actions;
    }

    // Everything else belongs to the application and brings the live screen
    // back into view.
    InputAction& action = push(actions, InputActionType::ForwardKey);
    action.key = in.key;
    action.mods = in.mods;
    return actions;
}

void InputRouter::layoutContextMenu(const MenuMetrics& metrics) {
    if (!menuOpen_) return;
    const int cw = std::max(1, metrics.cellWidth);
    const int ch = std::max(1, metrics.cellHeight);
    menuItemH_ = contextMenuItemHeight(ch);
    menuW_ = contextMenuWidth(cw, metrics.widestLabelPx);
    menuH_ = menuItemH_ * kMenuItemCount + 2 * kMenuPadding;

    const int ww = metrics.viewportWidth;
    const int wh = metrics.viewportHeight;
    // Never let the panel (and therefore its text) leave the window.
    menuW_ = std::clamp(menuW_, 1, std::max(1, ww - 4));
    menuH_ = std::clamp(menuH_, 1, std::max(1, wh - 4));
    menuX_ = std::clamp(menuX_, 2, std::max(2, ww - menuW_ - 2));
    menuY_ = std::clamp(menuY_, 2, std::max(2, wh - menuH_ - 2));
}

MenuGeometry InputRouter::menuGeometry() const {
    MenuGeometry geometry;
    geometry.x = menuX_;
    geometry.y = menuY_;
    geometry.w = menuW_;
    geometry.h = menuH_;
    geometry.itemHeight = menuItemH_;
    return geometry;
}

void InputRouter::openContextMenuAt(float x, float y,
                                    const MenuMetrics& metrics) {
    menuX_ = static_cast<int>(x);
    menuY_ = static_cast<int>(y);
    menuOpen_ = true;
    layoutContextMenu(metrics);
    const int row = menuItemAt(x, y);
    menuHover_ = menuItemEnabled(metrics.enabledMask, row) ? row : -1;
    // The panel owns the pointer now; a bar or rail hover underneath must
    // not stay painted.
    scrollbarHovered_ = false;
    railHoveredCommand_ = -1;
}

bool InputRouter::closeContextMenu() {
    if (!menuOpen_) return false;
    menuOpen_ = false;
    menuHover_ = -1;
    return true;
}

int InputRouter::menuItemAt(float x, float y) const {
    if (!menuOpen_) return -1;
    if (x < static_cast<float>(menuX_) ||
        x >= static_cast<float>(menuX_ + menuW_) ||
        y < static_cast<float>(menuY_) ||
        y >= static_cast<float>(menuY_ + menuH_)) {
        return -1;
    }
    const int local = static_cast<int>(y) - (menuY_ + kMenuPadding);
    if (local < 0) return -1;
    const int index = local / std::max(1, menuItemH_);
    if (index < 0 || index >= kMenuItemCount) return -1;
    // Rows cut off by a height-clamped panel are not drawn, so they must not
    // be clickable either.
    if ((index + 1) * menuItemH_ + kMenuPadding > menuH_) return -1;
    return index;
}

void InputRouter::resetClickState() {
    clickCount_ = 0;
    lastClickX_ = -1;
    lastClickY_ = -1;
    lastClickMs_ = 0;
    linkPressConsumed_ = false;
    // The bar geometry/visibility may have changed under the pointer; never
    // leave a drag, a reorder candidate or a hover bound to the old layout.
    reorderArmed_ = false;
    reorderDragging_ = false;
    reorderSourceId_ = 0;
    scrollbarDragging_ = false;
    scrollbarHovered_ = false;
    scrollbarPressButton_ = 0;
    scrollbarGrab_ = 0;
    scrollbarDragOffset_ = 0;
    railHoveredCommand_ = -1;
    railPressButton_ = 0;
    middleForwarded_ = false;
}

}  // namespace pt
