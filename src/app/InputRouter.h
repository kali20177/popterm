// Interaction state machine for the popup: which layer owns a pointer event.
//
// App owns SDL and turns events into the normalized structs below, together
// with the current tab-strip layout. The router applies the ownership rules
// once (strip -> menu -> marker rail/scrollbar/selection drag -> terminal)
// and returns actions for App to execute. Keeping the state here makes "one
// click, one owner" rules testable without a window, and keeps App from
// re-deriving them per branch.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/Hotkey.h"
#include "core/Rail.h"
#include "core/Scrollbar.h"
#include "core/Selection.h"
#include "core/TabBarLayout.h"
#include "core/UrlDetect.h"

namespace pt {

// Button numbers match the terminal mouse protocol: 1 left, 2 middle, 3
// right. Higher values are extra buttons and are only forwarded.
inline constexpr int kMouseLeft = 1;
inline constexpr int kMouseMiddle = 2;
inline constexpr int kMouseRight = 3;

// How far the pointer must travel on the tab bar before a press becomes a
// window move instead of a click. Small enough to feel immediate, large
// enough to ignore a shaky click.
inline constexpr float kWindowMoveThresholdPx = 4.0f;

// Key bindings App parsed from the config. The router matches them in a fixed
// order so one chord can only ever trigger one action.
struct InputBindings {
    HotkeySpec scrollUp;
    HotkeySpec scrollDown;
    HotkeySpec pageUp;
    HotkeySpec pageDown;
    HotkeySpec scrollTop;
    HotkeySpec scrollBottom;
    HotkeySpec copy;
    HotkeySpec paste;
    // Clears the local scrollback and asks the shell to redraw its screen.
    HotkeySpec clearScreen;
    HotkeySpec settings;
    HotkeySpec search;
    HotkeySpec newTab;
    HotkeySpec closeTab;
    HotkeySpec nextTab;
    HotkeySpec prevTab;
    // Window management. Minimize and hide both hide the popup: an accessory
    // window has no Dock icon to restore it from, so the global hotkey summons
    // it instead.
    HotkeySpec toggleZoom;
    HotkeySpec minimizeWindow;
    HotkeySpec hideWindow;
    HotkeySpec quitApp;
    // Pane split/focus/resize. The resize bindings are the only ones that
    // fire on auto-repeat (holding the arrow resizes continuously).
    HotkeySpec splitVertical;
    HotkeySpec splitHorizontal;
    HotkeySpec focusPaneLeft;
    HotkeySpec focusPaneRight;
    HotkeySpec focusPaneUp;
    HotkeySpec focusPaneDown;
    HotkeySpec resizePaneLeft;
    HotkeySpec resizePaneRight;
    HotkeySpec resizePaneUp;
    HotkeySpec resizePaneDown;
    // Zooms the focused pane to the tab's whole content area, or restores the
    // split layout. Pane state only; nothing is written to the config.
    HotkeySpec togglePaneZoom;
    // Session-local font zoom. Reset clears the override and returns to the
    // configured [font] size.
    HotkeySpec fontZoomIn;
    HotkeySpec fontZoomOut;
    HotkeySpec fontZoomReset;
};

// Everything App knows about the context-menu panel. Width and height depend
// on the localized labels and the font, so App computes the inputs; the router
// fits the panel to the viewport and hit-tests it.
struct MenuMetrics {
    int cellWidth = 1;
    int cellHeight = 1;
    int widestLabelPx = 0;
    int viewportWidth = 0;
    int viewportHeight = 0;
    // Bit i set = row i (MenuItem order) accepts a click. The app derives it
    // from the selection, tab and pane state; the router leaves clear rows
    // out of the hover and never fires their action.
    uint16_t enabledMask = static_cast<uint16_t>((1u << kMenuItemCount) - 1u);
};

struct MenuGeometry {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int itemHeight = 0;
};

struct PointerMove {
    float x = 0.0f;
    float y = 0.0f;
    int cellX = 0;
    int cellY = 0;
    uint16_t mods = 0;  // forwarded to the terminal verbatim
};

struct PointerButtonInput {
    float x = 0.0f;
    float y = 0.0f;
    int cellX = 0;
    int cellY = 0;
    int button = kMouseLeft;
    bool down = false;
    bool shift = false;
    uint16_t mods = 0;  // forwarded to the terminal verbatim
    uint64_t timeMs = 0;
    // SDL's click count for this press: 1 = single, 2 = double. Used by the
    // tab strip for the title-bar zoom gesture.
    int clicks = 1;
};

struct WheelInput {
    float x = 0.0f;
    float y = 0.0f;
    float deltaY = 0.0f;
    bool shift = false;
    uint16_t mods = 0;
};

struct KeyInput {
    uint32_t key = 0;   // SDL_Keycode
    uint16_t mods = 0;  // SDL_KMOD_* bits
    bool repeat = false;
    bool escape = false;
};

// The world an event lands in. The tab strip is laid out by App (it owns the
// tab list and the font metrics) and passed in for hit-testing.
struct PointerScene {
    const TabBarOverlay* tabBar = nullptr;
    MenuMetrics menu;
    bool windowVisible = true;  // false while the show/hide animation runs
    // The platform can move the window: directly (macOS/X11) or through the
    // Wayland compositor after the drag threshold. False only when no move
    // path is available, so tab clicks then stay press-based instead of
    // becoming a dead drag.
    bool windowMovable = false;
    bool hasTabs = false;
    bool mouseReporting = false;
    bool alternateScreen = false;
    // URL under the pointer, or nullptr when the pointer is over UI chrome or
    // not over a link. App computes it because the grid layout and the row
    // contents belong to it; the router only decides whether a modified click
    // opens it.
    const UrlSpan* link = nullptr;
    // Scrollback scrollbar, or nullopt when the bar is hidden (no history, the
    // alternate screen, or the show/hide animation). App builds the metrics
    // from the engine and the grid; the router hit-tests the track/thumb and
    // owns the drag.
    std::optional<ScrollbarMetrics> scrollbar;
    // Marker rail, or nullptr when hidden (fewer than two command anchors,
    // history not past one screen, the alternate screen, the show/hide
    // animation, rail.show off). App builds the overlay from the engine; the
    // router hit-tests the centred ladder frame and its rows and owns the
    // hover. Same chrome tier as the scrollbar: while the rail is visible its
    // frame consumes the pointer before the terminal underneath, and when it
    // is nullptr it has no effect at all.
    const MarkerRailOverlay* rail = nullptr;
    // Vertical extent of the pane grid in window points, for selection drags.
    // The router reports whether the raw pointer is above/below it so App can
    // scroll one line per tick while keeping the endpoint on the near edge.
    // Zero height means "no grid": every pointer position counts as inside.
    int gridTop = 0;
    int gridBottom = 0;
};

enum class InputActionType {
    None,
    Consume,             // event swallowed; no other effect
    MarkDirty,           // visible state changed; repaint
    BeginWindowMove,     // the tab-bar drag crossed the threshold; App moves
    ScrollTabs,          // delta (pixels, positive scrolls the row right)
    ActivateTab,         // tabId
    ActivateTabIndex,    // index: 0-based position in the tab strip
    CloseTab,            // tabId (0 = active tab)
    // A Cmd/Ctrl+drag dropped a tab body on another position. tabId is the
    // dragged tab, index the 0-based destination slot in the current order.
    ReorderTab,
    NewTab,
    OpenSettings,
    ToggleWindowZoom,  // double-click on the tab strip: fill/restore the screen
    HideWindow,        // minimize/hide binding: hide the popup
    QuitApp,           // quit binding: stop the resident process
    OpenSearch,
    SearchNext,       // Enter while the search field owns the keyboard
    SearchPrev,       // Shift+Enter
    SearchBackspace,  // delete one UTF-8 codepoint from the query
    SearchClose,      // Escape (or the search chord) closes the field
    OpenContextMenu,  // x, y (logical points)
    CloseContextMenu,
    MenuCopy,
    MenuPaste,
    MenuNewTab,
    MenuSplitRight,   // split the focused pane along the columns axis
    MenuSplitDown,    // split the focused pane along the rows axis
    MenuClosePane,
    MenuClearScreen,
    MenuTogglePaneZoom,  // zoom the focused pane, or restore the split layout
    MenuSettings,
    MenuHoverChanged,    // item
    OpenUrl,             // url: Cmd/Ctrl+click on a hovered link
    SelectionStart,      // x, y (cells), clicks
    SelectionUpdate,     // pointerX/pointerY (window points), region
    SelectionFinish,     // pointerX/pointerY, region, clicks, updateEnd
    ExtendSelection,     // key: Shift+arrow/Home/End
    ClearSelection,
    Copy,
    Paste,
    // Middle click on the grid: paste the primary selection, or the clipboard
    // when the platform has no primary. App owns the read.
    PastePrimary,
    ClearScreen,
    NextTab,
    PrevTab,
    SplitVertical,
    SplitHorizontal,
    FocusPaneLeft,
    FocusPaneRight,
    FocusPaneUp,
    FocusPaneDown,
    ResizePaneLeft,
    ResizePaneRight,
    ResizePaneUp,
    ResizePaneDown,
    TogglePaneZoom,  // zoom the focused pane, or restore the split layout
    FontZoomIn,     // one pixel larger, within the zoom range
    FontZoomOut,    // one pixel smaller, within the zoom range
    FontZoomReset,  // drop the session-local override
    ForwardMouseMove,    // x, y (cells), mods
    ForwardMouseButton,  // button, down, mods
    ForwardMouseWheel,   // steps, mods
    AlternateScroll,     // steps (Up/Down keys to the application)
    ForwardKey,          // key, mods
    ScrollLines,         // lines (positive scrolls up/back)
    ScrollbarDrag,       // offset: target scroll offset (lines above live)
    RailJump,            // offset: target scroll offset (lines above live)
    RailScroll,          // offset: target rail scroll inside the ladder frame
    ScrollUp,
    ScrollDown,
    ScrollTop,
    ScrollBottom,
    PageUp,
    PageDown,
};

struct InputAction {
    InputActionType type = InputActionType::None;
    int tabId = 0;
    int item = -1;
    int index = 0;  // ActivateTabIndex/ReorderTab: 0-based tab position
    int x = 0;  // logical points for the menu, cells for selection/mouse
    int y = 0;
    // Raw window-point pointer position and grid region for a selection drag.
    // App converts them against the drag's pane geometry; the router never
    // clamps them to a cell, so a pointer above/below the grid stays outside.
    float pointerX = 0.0f;
    float pointerY = 0.0f;
    GridRegion region = GridRegion::Inside;
    int clicks = 0;
    int lines = 0;
    int offset = 0;  // ScrollbarDrag: target scroll offset
    int steps = 0;
    int delta = 0;  // ScrollTabs: horizontal pixels
    int button = 0;
    uint32_t key = 0;
    uint16_t mods = 0;
    bool down = false;
    bool updateEnd = false;
    std::string url;  // OpenUrl: detected URL text (normalise at open time)
};

using InputActions = std::vector<InputAction>;

// The platform's link-opening modifier: Cmd+click on macOS, Ctrl+click
// elsewhere. App feeds the SDL_KMOD_* bits from the event; tests build the
// same bits through openLinkModifierMask().
uint16_t openLinkModifierMask();
bool openLinkModifier(uint16_t mods);

// The fixed tab-number chord: Cmd+1..9 on macOS, Ctrl+Shift+1..9 elsewhere.
// Not configurable; a user binding on the same keys is matched first.
uint16_t tabIndexModifierMask();

// The tab-drag modifier: Cmd on macOS, Ctrl elsewhere. Holding it while
// dragging a tab body reorders the strip; a plain drag still moves the window.
uint16_t tabReorderModifierMask();
bool tabReorderModifier(uint16_t mods);

class InputRouter {
public:
    InputActions pointerMove(const PointerMove& in, const PointerScene& scene);
    InputActions pointerDown(const PointerButtonInput& in,
                             const PointerScene& scene);
    InputActions pointerUp(const PointerButtonInput& in,
                           const PointerScene& scene);
    InputActions wheel(const WheelInput& in, const PointerScene& scene);
    // tabCount mirrors App's tab list: settings/new-tab/close and the
    // window/chrome chords still work at zero, terminal bindings, key
    // forwarding and tab-number switching do not.
    // searchOpen makes the search field own the keyboard: Enter/Shift+Enter,
    // Backspace and Escape become search actions and every other key is
    // swallowed instead of reaching the shell.
    InputActions keyDown(const KeyInput& in, const InputBindings& bindings,
                         std::size_t tabCount, bool searchOpen = false);

    // Layout/render queries. App calls layoutContextMenu() before drawing so
    // a language or font change cannot leave the panel's hit area stale.
    void layoutContextMenu(const MenuMetrics& metrics);
    MenuGeometry menuGeometry() const;
    bool menuOpen() const { return menuOpen_; }
    int menuHover() const { return menuHover_; }

    int hoveredTabId() const { return hoveredTabId_; }
    int hoveredCloseId() const { return hoveredCloseId_; }
    bool hoverPlus() const { return hoverPlus_; }
    bool hoverGear() const { return hoverGear_; }
    bool scrollbarHovered() const { return scrollbarHovered_; }
    bool scrollbarDragging() const { return scrollbarDragging_; }
    // A threshold crossing claimed the drag until its release (or an explicit
    // cancel). App defers the platform move request to the end of the event
    // batch and skips it when the release already cleared this claim.
    bool windowMoveStarted() const { return windowMoveStarted_; }
    // A selection drag owns its pane until the release, even when the pointer
    // crosses into a neighbouring pane.
    bool selectionDragging() const { return selDragging_; }
    // Command index (into the full paired command list) the pointer is over
    // (-1 = elsewhere, or over the frame with no row under the point). App
    // resolves it to the visible dash so the painter can highlight it and the
    // tooltip can name it; using the command index instead of the dash slot
    // keeps the highlight on the same command when the ladder scrolls.
    int railHoveredCommand() const { return railHoveredCommand_; }
    int clickCount() const { return clickCount_; }

    // External state changes (tab switched/closed, window hidden, config
    // applied). Each returns true when visible state changed, so the caller
    // knows to repaint.
    bool clearTabBarHover();
    // The bar can disappear under a stationary pointer (history cleared, alt
    // screen entered, window hidden); drop the hover so it cannot stick.
    bool clearScrollbarHover();
    // Same for the rail: the pointer leaving the window (no motion event
    // follows) or any external layout change must clear the highlight.
    bool clearRailHover();
    bool closeContextMenu();
    void clearTabBarPress() {
        tabBarPressConsumed_ = false;
        tabBarPressArmed_ = false;
        windowMoveStarted_ = false;
        reorderArmed_ = false;
        reorderDragging_ = false;
        reorderSourceId_ = 0;
        pendingTabBarActions_.clear();
    }
    void resetClickState();
    void cancelSelectionDrag() { selDragging_ = false; }
    // App could not start (or had to stop) the window move it was told about.
    // Motion must route normally again, but the strip press stays swallowed
    // until its release so no lone mouse-up reaches the shell.
    void cancelWindowMove() { windowMoveStarted_ = false; }

private:
    bool updateTabBarHover(const TabBarOverlay& bar, float x, float y,
                           bool windowVisible);
    bool tabBarDown(const PointerButtonInput& in, const PointerScene& scene,
                    InputActions& actions);
    bool tabBarUp(const PointerButtonInput& in, const PointerScene& scene);
    // Destination slot for a tab dropped at (x, y): the tab under the point,
    // the nearest tab in a gap, or -1 when the point is outside the strip's
    // scroll viewport (over the fixed icons, the padding, or off the bar).
    int reorderTargetIndex(const TabBarOverlay& bar, float x, float y) const;
    // Scrollbar press/drag helpers. A press on the track/thumb owns the
    // pointer until release, like a selection drag.
    bool scrollbarDown(const PointerButtonInput& in,
                       const PointerScene& scene, InputActions& actions);
    bool scrollbarMove(const PointerMove& in, const PointerScene& scene,
                       InputActions& actions);
    // Marker-rail press/hover helpers. No drag: a press on a dash jumps, any
    // press in the hot zone is chrome and owns its release.
    bool railDown(const PointerButtonInput& in, const PointerScene& scene,
                  InputActions& actions);
    bool railMove(const PointerMove& in, const PointerScene& scene,
                  InputActions& actions);
    int menuItemAt(float x, float y) const;
    void openContextMenuAt(float x, float y, const MenuMetrics& metrics);

    // Tab strip. Ids are 0 = none so layoutTabBar can take them directly.
    int hoveredTabId_ = 0;
    int hoveredCloseId_ = 0;
    bool hoverPlus_ = false;
    bool hoverGear_ = false;
    // A press on the strip owns its release even if the pointer wanders off.
    bool tabBarPressConsumed_ = false;
    // A left press on the strip is held until the pointer either crosses the
    // move threshold (window move) or releases below it (the deferred click).
    // The pending actions are replayed on the release so a drag never also
    // activates a tab.
    bool tabBarPressArmed_ = false;
    bool windowMoveStarted_ = false;
    // A Cmd/Ctrl press on a tab body is a reorder candidate: it arms the same
    // 4 pt threshold, but crossing it starts a tab drag instead of a window
    // move. The deferred click (activation) is dropped when the drag starts.
    bool reorderArmed_ = false;
    bool reorderDragging_ = false;
    int reorderSourceId_ = 0;
    float tabBarPressX_ = 0.0f;
    float tabBarPressY_ = 0.0f;
    InputActions pendingTabBarActions_;

    // Inline context menu. Geometry is in window points.
    bool menuOpen_ = false;
    int menuX_ = 0;
    int menuY_ = 0;
    int menuW_ = 0;
    int menuH_ = 0;
    int menuItemH_ = 0;
    int menuHover_ = -1;
    // The up that follows a menu click belongs to the menu, not the grid.
    bool menuClickConsumed_ = false;
    // The up that follows a Cmd/Ctrl+click on a link belongs to the link.
    bool linkPressConsumed_ = false;

    // Click counting and drag ownership. Only a single click drags; a word or
    // line selection (clicks >= 2) is fixed at the press.
    int clickCount_ = 0;
    int lastClickX_ = -1;
    int lastClickY_ = -1;
    uint64_t lastClickMs_ = 0;
    bool selDragging_ = false;
    float dragX_ = 0.0f;
    float dragY_ = 0.0f;
    GridRegion dragRegion_ = GridRegion::Inside;
    int pressCellX_ = 0;
    int pressCellY_ = 0;
    // The middle press was forwarded to a mouse-reporting application, so its
    // release must be forwarded too even if Shift changes in between.
    bool middleForwarded_ = false;

    // Scrollbar. The grab point is the press y minus the thumb top (or half
    // the thumb for a track click), so dragging keeps the handle under the
    // pointer instead of snapping it to the cursor.
    bool scrollbarHovered_ = false;
    bool scrollbarDragging_ = false;
    // A non-left press consumed on the bar owns its release too, so a
    // mouse-reporting application never sees a half click. 0 = none.
    int scrollbarPressButton_ = 0;
    int scrollbarGrab_ = 0;
    int scrollbarDragOffset_ = 0;  // last target emitted for this drag

    // Marker rail. Hover is the full-list command index under the pointer
    // (-1 = none); a press consumed on the rail owns its release whatever the
    // button, so a mouse-reporting application never sees a half click. 0 =
    // none.
    int railHoveredCommand_ = -1;
    int railPressButton_ = 0;
};

}  // namespace pt
