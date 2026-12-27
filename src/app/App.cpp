#include "app/App.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "app/Activation.h"
#include "app/AppInput.h"
#include "app/AttentionPolicy.h"
#include "app/Clipboard.h"
#include "app/Config.h"
#include "app/ConfigSchema.h"
#include "app/EventWake.h"
#include "app/InputRouter.h"
#include "app/MenuSpec.h"
#include "app/ShellIntegration.h"
#include "app/SingleInstance.h"
#include "app/TerminalSession.h"
#include "app/TextInput.h"
#include "app/ThemeSelection.h"
#include "app/UpdateCheck.h"
#include "app/UpdateHost.h"
#include "app/UpdateService.h"
#include "app/WindowController.h"
#include "app/WindowIcon.h"
#include "core/Attention.h"
#include "core/Bench.h"
#include "core/GridGeometry.h"
#include "core/Hotkey.h"
#include "core/Locale.h"
#include "core/Log.h"
#include "core/Memory.h"
#include "core/PaneTree.h"
#include "core/PixelDensity.h"
#include "core/Rail.h"
#include "core/Result.h"
#include "core/Scrollbar.h"
#include "core/Selection.h"
#include "core/TabBarLayout.h"
#include "core/UrlDetect.h"
#include "platform/IPlatform.h"
#include "platform/PlatformStartup.h"
#include "platform/PrimarySelection.h"
#include "render/PaintMath.h"
#include "render/Renderer.h"
#include "term/ChildReaper.h"
#include "term/IoThread.h"
#include "term/Pty.h"
#include "term/VTermEngine.h"
#include "ui/SettingsWindow.h"

namespace pt {
namespace {

#if defined(__APPLE__)
constexpr bool kIsMacOS = true;

// Option composes characters (Option+B -> ∫) unless the user asks for Meta.
// SDL's hint keeps the Alt modifier in both cases; "both" only stops
// composition so Option+letter reaches the engine as an ESC prefix.
void setMacOptionAsAltHint(bool optionAsMeta) {
    SDL_SetHint(SDL_HINT_MAC_OPTION_AS_ALT, optionAsMeta ? "both" : "none");
}
#else
constexpr bool kIsMacOS = false;
#endif

// A live edge drag is snapped once the pointer has been still for this long;
// a running show/hide transition retries after the shorter delay.
constexpr uint64_t kResizeSnapDelayMs = 150;
constexpr uint64_t kResizeSnapRetryMs = 50;

// Desktop notifications from OSC 9 / OSC 777 are rate limited globally: one
// system alert per this window, so a program that spams the sequences cannot
// flood the notification center. The excess is dropped and counted in a
// debug line; the content itself is never logged.
constexpr uint64_t kNotificationIntervalMs = 500;

// Wayland Vulkan runs without renderer vsync (see
// waylandVulkanNeedsVsyncWorkaround), so the main loop paces presents itself.
// This matches the animation tick: a continuous output stream must not render
// faster than display refresh.
constexpr uint64_t kFrameIntervalMs = 16;

struct Rgb {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
};

Rgb unpackRgb(uint32_t v) {
    return Rgb{static_cast<uint8_t>((v >> 16) & 0xFF),
               static_cast<uint8_t>((v >> 8) & 0xFF),
               static_cast<uint8_t>(v & 0xFF)};
}

std::string_view trimView(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
        s.remove_prefix(1);
    }
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
        s.remove_suffix(1);
    }
    return s;
}

// Double-click word boundary. ASCII punctuation commonly found in paths,
// URL fragments and identifiers counts as part of the word; any non-ASCII
// codepoint is treated as word content so CJK text selects as a run.
bool isWordCodepoint(uint32_t cp) {
    if (cp == 0 || cp == ' ') return false;
    if (cp >= 0x80) return true;
    const char ch = static_cast<char>(cp);
    return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' ||
           ch == '-' || ch == '.' || ch == '/' || ch == ':' || ch == '~';
}

int64_t steadyNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// One-shot SDL timer callback for the hidden/idle reclaim deadline. Pushing a
// user event wakes SDL_WaitEventTimeout without touching App state from the
// timer thread; the loop re-checks the policy on its own thread.
Uint32 SDLCALL pushMemoryReclaimEvent(void* userdata, SDL_TimerID, Uint32) {
    const uintptr_t packed = reinterpret_cast<uintptr_t>(userdata);
    const auto type = static_cast<Uint32>(packed & 0xFFFFu);
    const auto sequence = static_cast<uint32_t>(packed >> 16);
    SDL_Event event{};
    event.type = type;
    event.user.code = static_cast<Sint32>(sequence & 0x7FFFFFFFu);
    (void)SDL_PushEvent(&event);
    return 0;
}

// Loads the config for App. Config::load only fails when the path exists but
// cannot be read (a directory, permission denied); startup and reload both
// fall back to defaults in that case, exactly as a missing file always did.
// `context` is the log prefix ("config", "config reload"), so the wording is
// unchanged from the old bool + std::string* call sites.
bool isDisplayChangeEvent(Uint32 type) {
    return type >= SDL_EVENT_DISPLAY_FIRST && type <= SDL_EVENT_DISPLAY_LAST;
}

bool isWindowDisplayChangeEvent(Uint32 type) {
    return type == SDL_EVENT_WINDOW_DISPLAY_CHANGED ||
           type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED ||
           type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED;
}

Config loadConfigOrDefaults(const std::string& path, const char* context) {
    auto loaded = Config::load(path);
    if (!loaded) {
        logWarn("{}: {}", context, loaded.error().message.c_str());
        Config fallback;
        fallback.theme = makeDefaultTheme();
        fallback.path = path;
        return fallback;
    }
    if (!loaded->warnings.empty()) {
        logWarn("{}: {}", context, loaded->warnings.c_str());
    }
    return std::move(loaded->config);
}

}  // namespace

// One tab: a pane tree plus the sessions its leaves reference. Pane ids are
// session ids (stable while the pane exists); the tab id is a separate counter
// so closing the first pane never changes the tab's identity in the bar.
struct Tab {
    int id = 0;
    PaneTree tree;
    std::map<int, std::unique_ptr<TerminalSession>> sessions;
    int focused = 0;
    // Most recently focused pane last; stale ids are filtered on read so a
    // closed pane never takes focus back.
    std::vector<int> focusHistory;
    // Layout at the current window content rect, refreshed by computeGrid().
    PaneLayout layout;
    // Pane this tab currently shows over its whole content area, or 0 for the
    // normal split layout. Session state: it is followed by relayoutPanes(),
    // never written to the config, and dropped with the tab.
    int zoomedPaneId = 0;

    TerminalSession* session(int paneId) {
        const auto it = sessions.find(paneId);
        return it == sessions.end() ? nullptr : it->second.get();
    }
    const TerminalSession* session(int paneId) const {
        const auto it = sessions.find(paneId);
        return it == sessions.end() ? nullptr : it->second.get();
    }
    TerminalSession* focusedSession() { return session(focused); }
    const TerminalSession* focusedSession() const { return session(focused); }

    void noteFocus(int paneId) {
        if (paneId == 0 || !sessions.contains(paneId)) return;
        focused = paneId;
        focusHistory.erase(
            std::remove(focusHistory.begin(), focusHistory.end(), paneId),
            focusHistory.end());
        focusHistory.push_back(paneId);
    }

    // Most recent surviving pane other than the current focus; 0 when the
    // history has nothing usable.
    int previousFocus() const {
        for (auto it = focusHistory.rbegin(); it != focusHistory.rend(); ++it) {
            if (*it != focused && sessions.contains(*it)) return *it;
        }
        return 0;
    }
};

// One frame's context-menu contents: localized labels plus the enablement
// mask the router and the painter both read. Both derive from kMenuEntries,
// so the panel width, the hit area and the painted rows cannot disagree.
struct MenuState {
    std::array<std::string, kMenuItemCount> labels;
    uint16_t enabledMask = 0;
};

struct App::Impl {
    Config cfg_{};
    SDL_Window* window_ = nullptr;
    SDL_Renderer* sdlRenderer_ = nullptr;
    // Device pixels per window point; glyphs are rasterised at this density so
    // a HiDPI output samples the atlas 1:1 instead of upscaling 1x bitmaps.
    float pixelDensity_ = 1.0f;
    // Session-local font zoom in logical pixels; 0 follows cfg_.font.px. It is
    // never written back to the config and is cleared when the config's font
    // size itself changes.
    int fontZoomPx_ = 0;
    Renderer renderer_;
    IoThread io_;
    WindowController wc_;
    std::unique_ptr<IPlatform> platform_{};
    // Last configured hotkey string handed to the platform backend. An
    // unrelated settings change reuses a still-active registration (including a
    // pending portal session); a failed or cancelled one can retry on reload.
    std::optional<std::string> attemptedHotkey_;
    SingleInstance single_{};
    // External descriptor waiter (IPC/PTY/platform) that wakes SDL's event
    // wait; the app pushes a private user event from its worker thread.
    EventWake eventWake_;
    Uint32 wakeEventType_ = 0;
    // Clipboard policy (OSC 52, middle-click paste and copy_on_select). The
    // backend probes primary-selection support lazily once SDL's window exists:
    // prewarmed sessions install hooks before SDL_Init/window creation.
    SystemClipboard clipboard_;
    bool primarySelectionProbed_ = false;
    bool primarySelectionAvailable_ = false;

    // Tabs. Each tab owns a pane tree; the focused pane owns the visible
    // grid, keyboard focus and IME.
    std::vector<std::unique_ptr<Tab>> tabs_;
    size_t active_ = 0;
    int nextTabId_ = 1;
    int nextPaneId_ = 1;
    int nextShellNumber_ = 1;
    // Horizontal tab-row scroll, owned here (one int, not duplicated in the
    // router). layoutTabBar() clamps it; buildTabBar() stores the result and
    // refreshes the bound the wheel action clamps against.
    int tabBarScroll_ = 0;
    int tabBarMaxScroll_ = 0;

    // Teardown latch: the first cleanup() performs the whole ordered
    // shutdown; every later call is a no-op by construction.
    bool cleaned_ = false;
    bool sdlInitialized_ = false;
    bool rendererReady_ = false;
    bool ioStarted_ = false;
    bool running_ = false;
    bool dirty_ = true;
    bool focused_ = false;
    // Transient in-app attention reminder (visual bell / notification
    // fallback): start time of the current pulse and a one-shot latch for the
    // audible-bell fallback warning.
    uint64_t attentionStartMs_ = 0;
    bool attentionActive_ = false;
    bool audibleFallbackWarned_ = false;
    // Earliest time the next OSC 9/777 notification may leave the process.
    // The limiter is global: every tab and pane shares this deadline, so one
    // chatty program cannot starve the others indefinitely.
    uint64_t nextNotificationMs_ = 0;
    // Pure Wayland cannot keep xdg-shell toplevels always on top; skip the
    // SDL call there instead of treating its silent no-op as success.
    bool alwaysOnTopSupported_ = false;
    // The platform applies its own window chrome (macOS NSWindow layer rounds
    // the corners and draws the shadow). Elsewhere the renderer masks the
    // configured corner radius itself.
    bool nativeWindowChrome_ = false;
    // Anchor for the tab-bar drag: the window origin and global mouse position
    // taken when the threshold was crossed.
    struct WindowDragAnchor {
        int windowX = 0;
        int windowY = 0;
        float mouseX = 0.0f;
        float mouseY = 0.0f;
    };
    bool draggingWindow_ = false;
    // The router reported the threshold crossing during event handling; the
    // compositor request waits until the batch is drained so the private
    // Wayland pointer state matches the release/new press already queued.
    bool pendingWindowMove_ = false;
    WindowDragAnchor dragAnchor_{};
    // A live edge drag leaves the window at an arbitrary size while it runs;
    // snapping to whole cells waits until the drag settles. Snapping on every
    // resize event would feed the snapped frame back to AppKit and ratchet the
    // window away from the cursor.
    std::optional<uint64_t> resizeSnapDeadlineMs_;
    // Window-level grid: total cells, content size and tab bar geometry.
    // cols_/rows_ mirror the focused pane's grid, so selection/search/scroll
    // code keeps speaking in grid dimensions; per-pane geometry comes from the
    // active tab's cached PaneLayout.
    GridGeometry grid_{};
    int cols_ = 80;
    int rows_ = 24;

    // Selection, in absolute-row coordinates (0 is the oldest scrollback
    // line, historyLines() is the first live row). Display rows are derived
    // when the frame is built, so scrolling never moves the selection. The
    // drag itself (and click counting) lives in the router so one pointer
    // event has one owner.
    Selection sel_{};
    // Eviction counter value when sel_ was created. ScreenView reports a
    // monotonic count because historyLines() stops changing once the
    // scrollback byte budget is full.
    uint64_t selectionEvictedBase_ = 0;
    // Alt-screen state when sel_ was created. A transition in either
    // direction swaps the buffer the absolute rows describe, so the selection
    // is dropped; a selection made inside the alternate screen stays usable.
    bool selectionAltScreen_ = false;
    // Auto-scroll during a drag outside the grid. The router reports the raw
    // pointer and grid region; the app runs one 50 ms tick that scrolls a
    // line and pins the endpoint to the near edge.
    GridRegion selDragRegion_ = GridRegion::Inside;
    int selDragCol_ = 0;
    uint64_t selectionAutoscrollNextMs_ = 0;
    static constexpr uint64_t kSelectionAutoscrollMs = 50;

    // URL under the pointer, in display coordinates. hoverLinkRow_ makes the
    // row explicit because UrlSpan only carries columns; scrolling or resizing
    // moves the text under a stationary pointer, so those paths clear it.
    std::optional<UrlSpan> hoverLink_;
    int hoverLinkRow_ = -1;
    // Pane that owns hoverLink_; the pointer may be over an unfocused pane.
    int hoverLinkPane_ = 0;
    // Manual rail scroll (a wheel notch over the ladder) and the active
    // anchor it was taken at. Auto-centring resumes as soon as the viewport
    // moves to another command; -1 means "no manual scroll".
    int railManualScrollPx_ = -1;
    int railManualAnchorRow_ = -1;
    // Smooth hover growth of the rail marks. Kept here (not in the
    // frame-local overlay) so easing survives across frames; reset with the
    // pane/window UI state and whenever the rail disappears.
    RailHoverAnimation railHoverAnim_;
    // Divider hover/drag. The split id is stable while the tree exists; any
    // layout/tree change cancels the drag.
    int dividerDragSplitId_ = 0;
    int dividerDragTab_ = -1;
    bool dividerDragActive_ = false;
    int hoveredDividerSplitId_ = 0;
    SplitAxis hoveredDividerAxis_ = SplitAxis::Columns;
    // Pane whose selection drag is in flight: the drag stays there even when
    // the pointer crosses a divider.
    int selectionPane_ = 0;
    // Session the current pointer event routes to; null for window chrome.
    TerminalSession* actionTarget_ = nullptr;
    // System cursors are cached: SDL_CreateSystemCursor must not run per
    // motion event. The active state avoids redundant SDL_SetCursor calls.
    enum class HoverCursor { Default, Pointer, ResizeEW, ResizeNS };
    HoverCursor hoverCursor_ = HoverCursor::Default;
    SDL_Cursor* pointerCursor_ = nullptr;
    SDL_Cursor* ewCursor_ = nullptr;
    SDL_Cursor* nsCursor_ = nullptr;

    // In-terminal search. Opening seeds an empty query (last query is not
    // restored); matches stay in ScreenView absolute-row coordinates, where 0
    // is the oldest scrollback line, and are translated to display rows when
    // the frame is built. searchCurrent_ is a 0-based index, -1 when empty.
    bool searchOpen_ = false;
    std::string searchQuery_;
    std::vector<SearchMatch> searchMatches_;
    // Widest row span among searchMatches_ (see searchMatchSpanRows()), kept
    // so the per-frame highlight build only scans matches near the viewport
    // instead of the whole result list.
    int searchMaxSpanRows_ = 1;
    int searchCurrent_ = -1;
    // Set when the active tab produced output while the field is open. The
    // re-search is deferred to the next frame and throttled so a busy shell
    // cannot make every byte scan the scrollback.
    bool searchDirty_ = false;
    uint64_t searchRefreshEarliestMs_ = 0;
    static constexpr uint64_t kSearchRefreshThrottleMs = 200;
    // Keycodes whose press was owned by the search field (including the chord
    // that opened it). Their release must be swallowed even if the field
    // closed on the press (Escape, click), or the shell sees an orphan key-up.
    std::vector<SDL_Keycode> searchConsumedKeys_;
    // Keycodes whose press a binding consumed. macOS composes Option+Shift+=
    // into "±" and still sends SDL_EVENT_TEXT_INPUT after the consumed
    // key-down; that composed text must not reach the PTY. Entries are removed
    // by their key-up, or by a later unbound key-down that proves the entry is
    // stale (no text event followed).
    std::vector<SDL_Keycode> pendingTextKeys_;
    // A press inside the bar owns its release, so the terminal never sees a
    // stray mouse-up from the search panel.
    bool searchClickConsumed_ = false;
    // Rows/cols per search bar panel; geometry lives in GridGeometry so the
    // painter and the hit test use the same rectangle.
    static constexpr int kSearchBarCells = 28;

    // Cursor blink phase.
    bool cursorOn_ = true;
    uint64_t blinkNextMs_ = 0;

    std::string windowTitle_ = "popterm";
    // Compositor activation tokens kept until their own Wayland toplevel is
    // ready. Popup and settings are separate targets: a token for --settings
    // must never leak to the popup shown behind it, and a delayed child
    // window's token waits for its xdg_toplevel instead of being applied to a
    // bare wl_surface.
    std::string pendingPopupActivationToken_;
    std::string pendingSettingsActivationToken_;
    // One clear log line per process when a Wayland focus request has no
    // compositor token (tray, no-token IPC, or settings close).
    bool notedBestEffortFocus_ = false;
    // Resolved once per config apply; auto-detection on macOS allocates a
    // CFLocale, so it must not run per frame/per tab.
    UiLanguage uiLanguage_ = UiLanguage::English;

    InputBindings bindings_{};

    // Hover/press/repeat/menu ownership plus click counting. App only turns
    // SDL events into router inputs and executes the returned actions.
    InputRouter input_{};

    // Settings window (Dear ImGui, lazily initialised on first open). It owns
    // its own top-level SDL window, so the terminal's grid, size and focus are
    // independent of it.
    SettingsWindow settings_;
    bool settingsOpen_ = false;
    bool settingsFocused_ = false;
    // Set by any focus loss and consumed after the event batch drains: moving
    // focus between the terminal and the settings window also produces a
    // focus-lost event, which must not look like the app going away.
    bool focusHidePending_ = false;
    Config settingsSnapshot_{};
    Config settingsDraft_{};
    std::unique_ptr<UpdateService> updateService_;

    // Hidden/idle memory reclaim. The policy coalesces hidden activity and
    // arms one one-shot SDL timer only while hidden; the show/first-frame path
    // never calls releaseHeapPages().
    IdleReclaimer memoryReclaimer_{};
    SDL_TimerID memoryReclaimTimer_ = 0;
    uint64_t memoryReclaimTimerDueMs_ = 0;
    uint32_t memoryReclaimTimerSeq_ = 0;
    Uint32 memoryReclaimEventType_ = 0;

    // IME composition, SDL text-input on/off transitions, the stale-event
    // barrier and the cached SDL_SetTextInputArea() rectangle. The preedit is
    // drawn at the cursor and only the committed SDL_EVENT_TEXT_INPUT reaches
    // the PTY.
    TextInputState textInput_;

    // POPTERM_BENCH=1 timing probes.
    bool benchEnabled_ = false;
    int64_t runStartNs_ = 0;
    int64_t showRequestNs_ = 0;
    bool benchFirstFrameLogged_ = false;
    bool benchShowFrameLogged_ = false;
    bool promptLogged_ = false;

    // The platform tray (an NSStatusItem on macOS) is created after the first
    // presented frame instead of before the loop, or on the first idle turn
    // when the popup starts hidden. It is not needed to paint the first frame,
    // and moving it out of the init path shortens show-to-frame on a warm
    // prompt. Hotkey and IPC registration stay eager.
    bool trayPending_ = false;
    // Set after the first successful SDL_RenderPresent; the tray setup waits
    // for it so a show queued behind the shell prompt cannot create the tray
    // before the frame it is supposed to follow.
    bool renderedFirstFrame_ = false;
    // Automatic update checks start once the resident is ready to present:
    // after the first rendered frame, or after the first idle turn of a
    // hidden start (which never paints until summoned).
    bool updateAutoCheckArmed_ = false;

    // Wayland Vulkan runs without renderer vsync; pace presents from the main
    // loop using this deadline so continuous output cannot spin the renderer.
    bool paceFrames_ = false;
    uint64_t nextPresentMs_ = 0;

    // Failures that would otherwise repeat every frame.
    bool warnedVsync_ = false;
    bool warnedClear_ = false;
    bool warnedBlend_ = false;
    bool warnedPresent_ = false;
    bool warnedDrawColor_ = false;
    bool warnedClip_ = false;
    bool warnedViewport_ = false;
    bool warnedRenderScale_ = false;

    // Last window frame from WindowController::tick. The renderer reads the
    // reveal/cover fields for the render-level animation styles.
    PresentationFrame presentationFrame_{};

    // Reused per-frame overlays and pane list. The builders clear and refill
    // these in place so animation frames keep container capacity instead of
    // reallocating, and FrameScene points into them for the draw call.
    PreeditOverlay preeditScratch_;
    MenuOverlay menuScratch_;
    TabBarOverlay tabBarScratch_;
    std::vector<TabInfo> tabInfoScratch_;
    SearchOverlay searchScratch_;
    std::vector<SearchHighlight> searchHighlightsScratch_;
    LinkHighlight linkScratch_;
    ScrollbarOverlay scrollbarScratch_;
    MarkerRailOverlay railScratch_;
    mutable std::vector<RailCommand> railCommandScratch_;
    RailTooltip railTooltipScratch_;
    std::vector<PaneScene> paneScratch_;
    PaneBorderRects focusBorderScratch_;

    // Backstop only. run() owns deterministic release (see the comment on
    // cleanup()); this destructor exists for early returns and for callers
    // that destroy the App without run() completing. cleanup() is guarded,
    // so the backstop call after run() is a true no-op.
    Impl();
    ~Impl() { cleanup(); }

    int run(std::string_view initialCommand, std::string_view activationToken);
    ClipboardBackend makeClipboardBackend();
    TextInputState::Backend makeTextInputBackend();
    // Text input is enabled only while the visible terminal popup owns the
    // keyboard (not while hidden, unfocused, in settings, or with no tab).
    bool textInputDesired() const;
    void syncTextInput();
    // Context switch while the popup stays active (pane/tab/search/settings):
    // cancels the old IME context and restarts input when still appropriate.
    void resetTextInputContext();
    // Hide/focus-loss/cleanup path: stops input and arms the stale barrier
    // without restarting.
    void suspendTextInput();

    // Single teardown path, idempotent by construction: the first call tears
    // everything down in the order below and latches cleaned_; later calls
    // return before touching SDL, the reaper or the log. Stages that never
    // ran (partial init) are skipped by their own flags.
    void cleanup();
    void checkSdl(bool ok, bool& warned, const char* what);
    void computeGrid(int windowW, int windowH);
    void contentSize(int* outW, int* outH) const;
    // Smallest window the resize code allows: 20 whole columns and 3 rows with
    // the current cell metrics, padding and tab bar.
    WindowSize minimumWindowSize() const;
    // Nearest whole-cell size to a raw window, used by the deferred snap.
    WindowSize nearestWindowSize(int w, int h) const;
    // Snap the settled window to the nearest cell size (after a live drag).
    void snapResizeToCells();
    FontSpec displayFont() const;
    bool updatePixelDensity();
    void logRasterDensity() const;
    void refreshPixelDensity();
    // Display add/remove/move/scale/bounds change: refresh the controller's
    // usable area, zoom target and pin clamp before the raster density, which
    // early-outs when the backing scale did not change.
    void refreshDisplayState();
    // One zoom step (or a reset) from the font size currently in effect.
    void zoomFont(int deltaPx);
    void resetFontZoom();
    // Applies a new zoom override (0 = follow the config): reloads the atlas,
    // re-fits the grid to the current window size and keeps the window rect.
    // A layout that cannot fit the pane minimum (20x3 cells) or a failed font
    // load leaves the previous override in place.
    void applyFontZoom(int nextZoomPx);

    // Tabs -------------------------------------------------------------------
    Tab* activeTabModel();
    const Tab* activeTabModel() const;
    // Focused session of the active tab; the grid/focus/IME owner.
    TerminalSession* activeSession();
    const TerminalSession* activeSession() const;
    VTermEngine& engine();
    int tabIndexById(int id) const;
    // I/O routing: match the I/O thread's registration handle, never the id.
    TerminalSession* sessionForChannel(const IoThread::ChannelPtr& channel);
    int tabIndexForChannel(const IoThread::ChannelPtr& channel) const;
    int paneIdForChannel(const IoThread::ChannelPtr& channel) const;
    // Directory a new tab/pane should inherit from the focused shell, or empty
    // to let the PTY fall back to $HOME. See resolveInheritedDirectory().
    std::string inheritedDirectory();
    std::unique_ptr<TerminalSession> newSession(int cols, int rows,
                                                std::string cwd);
    std::unique_ptr<Tab> makeTab(std::unique_ptr<TerminalSession> session);
    void addTab();
    void closeTab(size_t index);
    // Drops decoded images and cached textures owned by every pane in a tab.
    // Used when a tab is hidden or closed so its images no longer count
    // against the image/texture budgets.
    void releaseTabGraphics(Tab& tab);
    // Closes one pane; the last pane closes the tab. Focus falls back to the
    // tab's focus history, then to the sibling subtree's top-left leaf.
    void closePane(size_t tabIndex, int paneId);
    void splitFocusedPane(SplitAxis axis);
    void resizeFocusedPane(PaneDirection dir);
    // Shows the focused pane over the tab's whole content area, or restores
    // the split layout when that pane is already zoomed. Only the visible
    // panes receive a PTY resize; window size and frame are left alone.
    void togglePaneZoom();
    void focusPane(int paneId);
    void activateTab(size_t index);
    // Moves the tab at `source` to `target` (positions in tabs_). Only the
    // strip order changes: the active tab and every pane keep their identity,
    // and the active index is recomputed from its id. The order is session
    // state and is not written to the config.
    void reorderTab(size_t source, size_t target);
    bool ensureTab();
    // Drops UI state that belonged to a visible window (search, hover link,
    // live selection drag, tab press, click counting). Shared by every hide
    // start and by the controller's onHidden callback; idempotent.
    void clearWindowUiState();
    void hideWindow();
    void resetClickState();
    // Drops the focused pane's transient UI state (selection, search, hover,
    // preedit, IME rect, click/drag ownership, rail scroll). Shared by focus
    // changes, splits and closes.
    void resetPaneUiState();
    void resizePanes();
    int frameWidth() const;
    int tabBarHeight() const;
    void buildTabBar(int windowWidth, TabBarOverlay& out);
    void clearTabBarHover();
    // Scrolls the tab row just enough to show `tabId` (active tab after a
    // switch, a new tab, or a close that moved the selection).
    void revealTabInBar(int tabId);
    // Per-pane geometry helpers. focusedSlot() is null when the active tab has
    // no live pane; focusedGeometry() then falls back to the window grid.
    const PaneSlot* focusedSlot() const;
    const PaneSlot* paneSlot(const Tab& tab, int paneId) const;
    GridGeometry paneGeometry(const PaneSlot& slot) const;
    GridGeometry focusedGeometry() const;
    // Keeps cols_/rows_ (selection clamping, page keys) in step with the
    // focused pane after a focus/tab change that does not recompute layouts.
    void syncFocusedGrid();
    // Minimum cells for the active tab's tree (a single leaf when empty).
    PaneMinSize activeMinSize() const;
    // Pixels the active tab's tree spends outside its text cells (gutters and
    // each pane's right chrome lane).
    PaneSpan activeContentSpan() const;
    // Applies the tree-derived minimum to the SDL window (grows a window that
    // fell below it after a font/padding change).
    void updateWindowMinimum();
    PaneLayoutContext paneLayoutContext(int windowW, int windowH) const;
    // Recomputes every tab's cached layout at the current content rect and
    // syncs cols_/rows_ with the focused pane.
    void relayoutPanes(int windowW, int windowH);
    // Same, using the window's current size (or the content size while the
    // window is unavailable). Used after a split/close changes the tree.
    void refreshPaneLayouts();
    // The tab's split layout at the current window size, ignoring any zoom.
    // Focus navigation and split enablement read this while the pane is zoomed,
    // because the zoomed layout has one slot and no neighbours.
    PaneLayout unzoomedLayout(const Tab& tab) const;

    void showWindow(std::string_view activationToken = {});
    void toggleWindow(std::string_view activationToken = {});
    // Raise a visible-but-unfocused popup without a hide/show round trip; the
    // shared summon step for the hotkey, IPC and tray. `activationToken` is
    // the Wayland compositor token from the triggering action, if any.
    void raiseWindow(std::string_view activationToken = {});
    // Raise a visible-but-unfocused popup and pull a pin that drifted off its
    // display back into view, exactly like a summon from hidden.
    void recallWindow(std::string_view activationToken = {});
    // Attempts platform token activation for `window`. Returns true when the
    // request was sent or the best-effort fallback ran; returns false only
    // when the target Wayland toplevel is not ready yet and the caller must
    // keep/deliver the token on a later tick.
    bool attemptActivation(SDL_Window* window,
                           std::string_view activationToken = {});
    // Retries tokens held for a delayed Wayland toplevel. Called once per loop
    // turn after the window controller tick.
    void tickPendingActivation();
    // Idle/hidden memory reclaim. Only due while the popup is Hidden with no
    // pending show and settings closed.
    void tickMemoryReclaim(uint64_t nowMs);
    void reclaimIdleMemory(bool deep);
    void syncMemoryReclaimTimer(uint64_t nowMs);
    void cancelMemoryReclaimTimer();
    // Reports hidden-path activity (output, cleared scrollback/closed panel)
    // so the reclaim trims after the burst goes quiet.
    void noteMemoryActivity();
    // Logs the one-per-process best-effort Wayland focus notice when there is
    // no token to hand to xdg_activation_v1.
    void noteBestEffortWaylandFocus();
    // Tab-bar drag: the router reports the threshold crossing, App owns the
    // SDL position calls and the anchor taken at that moment. The move is
    // sampled every loop turn (not only on motion events, which a fast fling
    // can starve) and on each motion event for lower latency.
    void beginWindowMove();
    void tickWindowMove();
    void cancelWindowMove();
    // Tab-bar double-click: fill the usable screen area, or restore the
    // pre-zoom frame. Not fullscreen; see WindowController::toggleZoom().
    void toggleWindowZoom();
    void setupTray();
    void updateLogicalPresentation(int windowW, int windowH);
    void syncLogicalPresentation();
    // Logical-to-backing-pixel scale of the current framebuffer, for physical
    // pixel snapping. Fails when no logical presentation or output size exists.
    Result<std::pair<float, float>> renderPixelScale() const;
    void registerHotkey();
    void onWindowResized(int eventW, int eventH);
    void handleEvent(const SDL_Event& event);
    void handleKeyDown(const SDL_Event& event);
    void handleMouseButton(const SDL_Event& event);
    void handleMouseMotion(const SDL_Event& event);
    void handleMouseWheel(const SDL_Event& event);
    void handleTextEditing(const SDL_Event& event);
    void clearPreedit();
    void updateTextInputArea();
    void closeContextMenu();
    MenuMetrics menuMetrics() const;
    // Localized rows and enablement for the context menu. Derived from the
    // selection, the active tab and its focused pane.
    MenuState menuState() const;
    // The rail overlay is frame-local (the marks span is only valid until the
    // next engine mutation), so pointer events rebuild it into a caller-owned
    // scratch: the returned scene points into it.
    // Scene for the pane under the pointer (or the drag pane). `slot` is that
    // pane's current layout slot and `session` its terminal; chrome is
    // attached only when the pane is the focused one.
    PointerScene pointerScene(const TabBarOverlay& bar, int paneId,
                              const PaneSlot* slot, TerminalSession* session,
                              MarkerRailOverlay& railScratch) const;
    // The active session's rail overlay, empty when the rail is hidden. Both
    // the frame and the pointer scene build through this one path so the
    // painter and the router agree on the geometry.
    void buildMarkerRail(MarkerRailOverlay& out) const;
    // The hover preview for the rail's hovered dash, anchored at the last
    // pointer position (the preview follows the mouse), empty (hidden) when
    // no dash is hovered or no pointer position is known. Frame-local like
    // the rail itself: the command text is re-extracted from the marks every
    // frame, so engine mutations can never leave a stale preview behind.
    void buildRailTooltip(const MarkerRailOverlay& rail, int windowW,
                          int windowH, RailTooltip& out) const;
    void runActions(const InputActions& actions);
    void noteShowRequest();
    void noteShellPrompt();
    void loadBindings();
    void applyWindowChrome();
    void openSettings(std::string_view activationToken = {},
                      SettingsTab initialTab = SettingsTab::Appearance);
    void updateTrayUpdateLabel();
    // focusTerminal returns the keyboard to the popup after the settings
    // window goes away. Hide paths pass false so the popup is not raised just
    // before it animates out.
    void closeSettings(bool focusTerminal = true);
    // Either popterm window counts as the app having focus. The popup must
    // only hide when focus left both of them.
    bool appFocused() const;
    // Translates platform and renderer capabilities into the panel's gating
    // struct (no platform/renderer headers reach popterm_ui).
    SettingsCapabilities settingsCapabilities() const;
    // Events carrying the settings window's ID belong to ImGui, not to the
    // terminal's focus/input bookkeeping.
    void handleSettingsEvent(const SDL_Event& event);
    // Applies hide_on_focus_loss once the current event batch has settled.
    void evaluateFocusLoss(uint64_t nowMs);
    // Validates the panel draft, patches the config file and applies it live.
    // Returns false when nothing was applied; the panel stays open with the
    // error visible.
    bool applySettings();
    void applyConfig(Config next);
    void applyUpdateConfig();
    std::string configPath() const;
    ShellIntegrationEnv shellIntegrationEnv() const;
    void runShellIntegrationInstall();
    void handleCommand(std::string_view command,
                       std::string_view activationToken = {});
    void reloadConfig();
    // Event-loop sleep support: all descriptors that can wake the main loop
    // and the earliest timed deadline (or -1 for an indefinite wait).
    std::vector<EventWake::WatchFd> loopWakeFds() const;
    Sint32 loopWaitTimeoutMs(uint64_t nowMs) const;
    void selectAt(int x, int y, int clicks);
    void clearSelection();
    bool hasSelection() const;
    // Absolute selection -> display range for the frame's focused pane.
    std::optional<SelRange> displaySelection() const;
    // Shared keyboard selection extension: seeds the anchor at the terminal
    // cursor when there is none, then moves the endpoint by one key.
    void extendSelection(uint32_t key);
    // Applies a router drag point. `allowAutoscroll` starts/keeps the timer
    // for an above/below pointer; the release passes false and stops it.
    void updateSelectionEndpoint(float x, float y, GridRegion region,
                                 bool allowAutoscroll);
    void stopSelectionAutoscroll();
    void tickSelectionAutoscroll(uint64_t nowMs);
    // Advances the rail's smooth hover growth against the loop clock; marks
    // the frame dirty while a mark is still moving.
    void tickRailHover(uint64_t nowMs);
    // Re-anchors an absolute selection after scrollback eviction and drops it
    // when the alternate screen or a replaced engine makes it meaningless.
    void syncSelectionWithEngine();
    TerminalSession* selectionSession();
    // URL hover: detection is pure core code; App owns the pointer hit-test,
    // the display row and the cached system cursor.
    std::optional<UrlSpan> linkAtPoint(int paneId, float x, float y,
                                       int* row) const;
    void updateHoverLink(float x, float y);
    void clearHoverLink();
    void syncHoverCursor();
    // Divider hit-testing and drag. A divider under the pointer is chrome:
    // motion is consumed, the cursor changes, and a left press drags it. The
    // focused pane's scrollbar wins inside its own rect (the two bands overlap
    // by 3 px at a pane boundary).
    const PaneDivider* dividerUnderPointer(float x, float y) const;
    void beginDividerDrag(const PaneDivider& divider, int tabIndex);
    void updateDividerDrag(float x, float y);
    void endDividerDrag();
    void cancelDividerDrag();
    int paneUnderPointer(float x, float y) const;
    void scrollByLines(int lines);
    // Absolute viewport move (0 = live screen). Keeps the hover/selection
    // bookkeeping that a wheel/key/scrollbar scroll all share.
    void setScrollOffset(int offset);
    // Search: ownership of the query and the match list. The key/text event
    // routing lives in handleEvent/handleKeyDown; these only mutate state and
    // ask the engine for matches/reveals.
    void openSearch();
    // resetInput=false lets callers that already perform a broader context
    // reset avoid a second Stop/Start toggle.
    void closeSearch(bool resetInput = true);
    void refreshSearch();
    // preserveCurrent: keep highlighting the match nearest the previous one
    // (periodic output refresh) instead of selecting/revealing the first hit.
    void refreshSearchMatches(bool preserveCurrent);
    // Re-run the query if output marked it dirty and the throttle allows it.
    // Called before the frame translates matches to display rows.
    void refreshSearchForOutput();
    void searchStep(int delta);
    void searchBackspace();
    void searchAppend(std::string_view text);
    void buildSearchHighlights(std::vector<SearchHighlight>& out) const;
    void copySelection();
    // copy_on_select: write the clipboard (and the Linux primary) after a
    // mouse selection is released. No-op when the key is off.
    void copySelectionOnSelect();
    // Text of the current selection, empty when nothing is selected.
    std::string selectionText();
    void pasteClipboard();
    // Shared paste path: bracketed paste through the engine. Primary reads the
    // primary selection on Linux and the clipboard elsewhere/without one.
    void pasteFrom(VTermEngine::ClipboardTarget target);
    // Drops the local scrollback and asks the shell for Ctrl+L, so the live
    // screen comes back. Shared by the binding and the context menu.
    void clearScreen();
    void resetCursorBlink();
    // Drains the OSC 9 / OSC 777 queue of every pane and hands at most one
    // notification per limiter window to the platform. A focused app, a
    // disabled switch and a missing backend never reach notify().
    void drainNotifications(uint64_t nowMs);
    // Handles one BEL burst according to [term] bell and the app focus. An
    // unavailable or failed audible path warns once and shows visual
    // attention instead of failing silently.
    void handleBell(uint64_t nowMs);
    // Starts the transient in-app attention border and attempts a best-effort
    // platform flash as a supplement.
    void triggerAttention(uint64_t nowMs);
    // Keeps the frame dirty while the pulse plays and clears it at expiry.
    void tickAttention(uint64_t nowMs);
    float attentionStrength(uint64_t nowMs) const;
    void warnAudibleBellUnavailable();
    void warnIfAudibleUnavailable();
    void syncTitle();
    int cellX(float windowX) const;
    int cellY(float windowY) const;
    void renderFrame();
    // The settings window has its own renderer; it is presented there and its
    // edits are applied after the present, exactly like the in-window overlay
    // used to do inside renderFrame().
    void renderSettingsFrame();
    // Crt style: the placeholder picture over the scene.
    void paintCrtPlaceholder(int w, int h, const CrtFrame& crt);
};

App::Impl::Impl()
    : clipboard_(makeClipboardBackend()), textInput_(makeTextInputBackend()) {}

TextInputState::Backend App::Impl::makeTextInputBackend() {
    TextInputState::Backend backend;
    backend.isActive = [this] {
        return window_ && SDL_TextInputActive(window_);
    };
    backend.start = [this] { return window_ && SDL_StartTextInput(window_); };
    backend.stop = [this] { return window_ && SDL_StopTextInput(window_); };
    backend.setArea = [this](const TextInputRect* rect) {
        if (!window_) return;
        if (rect) {
            const SDL_Rect area{rect->x, rect->y, rect->w, rect->h};
            SDL_SetTextInputArea(window_, &area, 0);
        } else {
            SDL_SetTextInputArea(window_, nullptr, 0);
        }
    };
    backend.warn = [](std::string_view message) { logWarn("{}", message); };
    backend.failureMessage = [] {
        const std::string error = SDL_GetError();
        const char* driver = SDL_GetCurrentVideoDriver();
        const bool wayland =
            classifyVideoDriver(driver ? driver : "") ==
            VideoDriverKind::Wayland;
        return textInputFailureMessage(wayland, error);
    };
    return backend;
}

bool App::Impl::textInputDesired() const {
    return window_ && focused_ && wc_.isVisible() && !settingsOpen_ &&
           !tabs_.empty();
}

void App::Impl::syncTextInput() { textInput_.sync(textInputDesired()); }

void App::Impl::resetTextInputContext() {
    textInput_.resetContext(textInputDesired(), SDL_GetTicksNS());
}

void App::Impl::suspendTextInput() {
    textInput_.resetContext(false, SDL_GetTicksNS());
}

ClipboardBackend App::Impl::makeClipboardBackend() {
    ClipboardBackend backend;
    backend.setClipboard = [](std::string_view text) {
        const std::string value(text);
        if (!SDL_SetClipboardText(value.c_str())) {
            logWarn("clipboard write failed: {}", SDL_GetError());
            return false;
        }
        return true;
    };
    backend.getClipboard = [] {
        char* text = SDL_GetClipboardText();
        if (!text) {
            // A read can fail when no selection owner exists (middle-click
            // paste is a normal way to discover that); callers treat it as
            // empty.
            logDebug("clipboard read failed: {}", SDL_GetError());
            return std::string{};
        }
        std::string value(text);
        SDL_free(text);
        return value;
    };
    backend.setPrimary = [](std::string_view text) {
        const std::string value(text);
        if (!SDL_SetPrimarySelectionText(value.c_str())) {
            logDebug("primary selection write failed: {}", SDL_GetError());
            return false;
        }
        return true;
    };
    backend.getPrimary = [] {
        char* text = SDL_GetPrimarySelectionText();
        if (!text) {
            logDebug("primary selection read failed: {}", SDL_GetError());
            return std::string{};
        }
        std::string value(text);
        SDL_free(text);
        return value;
    };
    backend.primaryAvailable = [this] {
        if (!window_) return false;
        if (!primarySelectionProbed_) {
            primarySelectionProbed_ = true;
            primarySelectionAvailable_ =
                platformPrimarySelectionAvailable(window_);
            logInfo("clipboard: primary selection {}",
                    primarySelectionAvailable_
                        ? "available"
                        : "unavailable (primary targets use the clipboard)");
        }
        return primarySelectionAvailable_;
    };
    return backend;
}

int App::Impl::run(std::string_view initialCommand,
                   std::string_view activationToken) {
    // Must run before SDL_Init: POPTERM_XWAYLAND=1 requests
    // SDL_HINT_VIDEO_DRIVER=x11,wayland (XWayland first, then Wayland).
    // No-op on non-Linux platforms.
    applyPlatformStartupHints();
    // Explicit app metadata (Wayland app_id popterm, version, name) so the
    // toplevel groups with popterm.desktop instead of the executable default.
    applyPlatformAppIdentity();

    benchEnabled_ = SDL_getenv("POPTERM_BENCH") != nullptr;
    if (benchEnabled_) runStartNs_ = steadyNs();

    int64_t benchStageNs = runStartNs_;
    auto benchStage = [&](const char* name) {
        if (!benchEnabled_) return;
        const int64_t now = steadyNs();
        logInfo("bench: {:<12} {:.1f} ms", name,
                static_cast<double>(now - benchStageNs) / 1e6);
        benchStageNs = now;
    };

    auto fail = [this]() -> int {
        cleanup();
        return 1;
    };

    // Invalid entries fall back to their defaults; a broken file must never
    // keep the terminal from starting.
    cfg_ = loadConfigOrDefaults(Config::defaultPath(), "config");
    benchStage("config.load");

    // One resident process owns the socket and the global hotkey. A second
    // launch must not become another daemon (and must never take the hotkey
    // away from the first): straight command launches were already forwarded
    // by main(), so reaching this point with a live server means "just exit".
    if (SingleInstance::probe(SingleInstance::defaultPath())) {
        logInfo("another popterm instance is running; exiting");
        return 0;
    }

    // Start the shell before SDL: zsh + prompt frameworks take a few hundred
    // milliseconds, and that time overlaps SDL init instead of showing an empty
    // popup. The real grid size arrives with pty.resize() below; until then the
    // child only sees a provisional 100x30 window. app.prewarm = false defers
    // the spawn to the first summon instead.
    if (cfg_.prewarm) {
        if (benchEnabled_) {
            // Absolute from App::run() to the moment the shell spawn starts.
            logInfo("bench: spawn at {:.1f} ms",
                    static_cast<double>(steadyNs() - runStartNs_) / 1e6);
        }
        std::unique_ptr<TerminalSession> first = newSession(100, 30, {});
        if (!first) return 1;
        tabs_.push_back(makeTab(std::move(first)));
        active_ = 0;
    }
    benchStage("pty");

    // Everything below is needed for rendering or events but not to start the
    // shell, so it runs after the spawn: the shell prompt is the critical path,
    // and every millisecond spent here would otherwise delay the child. The
    // single-instance probe above stays before the spawn on purpose.
    //
    // Advertise the file this daemon actually loaded. `--import-theme` patches
    // a path and compares it against this before asking for a reload; a
    // resident started with a different --config must not re-read its own
    // file and silently discard the import. Advertise an absolute path so the
    // comparison does not depend on the daemon's working directory. The IPC
    // socket is not listening yet, so the hello cannot see a missing path.
    {
        std::error_code ec;
        const std::filesystem::path loaded = configPath();
        const std::filesystem::path absolute =
            std::filesystem::absolute(loaded, ec);
        single_.setConfigPath(ec ? loaded.string() : absolute.string());
    }
    benchStage("config.paths");
    // Resolved once per config apply (auto-detection on macOS allocates
    // CFLocale objects); every reader below is past this point and rendering
    // has not started. uiLanguage_ stays at its English default until here.
    uiLanguage_ = resolveUiLanguage(cfg_.language);
    benchStage("config.lang");
    // Only key events consult the bindings; the prewarmed shell does not.
    loadBindings();
    benchStage("config.keys");

#if defined(__APPLE__)
    // Menu-bar agent behaviour: no Dock icon, no app-switcher entry.
    SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
    // Must run before SDL_Init. "none" keeps Option as a composing key;
    // "both" stops composition so Option+letter arrives as Meta.
    setMacOptionAsAltHint(cfg_.macOptionAsMeta);
#endif
    bool sdlInitOk = false;
    std::string sdlInitError;
    bool libdecorScopeApplied = false;
    {
        // Linux/Wayland: keep SDL_Init from loading libdecor's GTK plugin.
        // The override and stderr filter end as soon as SDL_Init returns.
        PlatformStartupScope startupScope;
        libdecorScopeApplied = startupScope.applied();
        sdlInitOk = SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
        if (!sdlInitOk) {
            const char* error = SDL_GetError();
            sdlInitError = error ? error : "";
        }
    }
    if (!sdlInitOk) {
        logError("SDL_Init failed: {}", sdlInitError);
        return 1;
    }
    sdlInitialized_ = true;
    if (const char* driver = SDL_GetCurrentVideoDriver()) {
        logInfo("video: driver {}", driver);
        if (libdecorScopeApplied &&
            classifyVideoDriver(driver) == VideoDriverKind::Wayland) {
            logDebug("startup: skipped libdecor plugin discovery during "
                     "SDL_Init (LIBDECOR_PLUGIN_DIR restored)");
        }
    }
    benchStage("sdl-init");

    window_ = SDL_CreateWindow("popterm", cfg_.window.widthPx,
                               cfg_.window.heightPx,
                               SDL_WINDOW_BORDERLESS | SDL_WINDOW_HIDDEN |
                                   SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                   SDL_WINDOW_RESIZABLE |
                                   SDL_WINDOW_TRANSPARENT);
    if (!window_) {
        logError("SDL_CreateWindow failed: {}", SDL_GetError());
        return fail();
    }
    // Resolve clipboard primary support as soon as SDL's window exists: it
    // needs the Wayland wl_display pointer, and the prewarmed shell's output
    // (which can contain OSC 52) may be fed before the first event.
    (void)clipboard_.primaryAvailable();
    // Best effort: the PNG may be absent from a custom install, and a Wayland
    // compositor may lack xdg_toplevel_icon_v1; both keep the terminal usable.
    applyWindowIcon(window_);

    sdlRenderer_ = SDL_CreateRenderer(window_, nullptr);
    if (!sdlRenderer_) {
        logError("SDL_CreateRenderer failed: {}", SDL_GetError());
        return fail();
    }
    const char* const rendererName = SDL_GetRendererName(sdlRenderer_);
    const char* const videoDriver = SDL_GetCurrentVideoDriver();
    const bool disableVsync = waylandVulkanNeedsVsyncWorkaround(
        videoDriver ? videoDriver : "", rendererName ? rendererName : "");
    checkSdl(SDL_SetRenderVSync(sdlRenderer_, disableVsync ? 0 : 1),
             warnedVsync_, "SDL_SetRenderVSync");
    if (disableVsync) {
        logInfo("renderer: Vulkan on Wayland runs without vsync to avoid an "
                "SDL3 FIFO commit-barrier hide/show race");
    }
    paceFrames_ = disableVsync;
    updatePixelDensity();
    logRasterDensity();
    benchStage("window+gfx");

    if (auto init = renderer_.init(sdlRenderer_, displayFont(), cfg_.theme);
        !init) {
        logError("renderer init failed: {}", init.error().message.c_str());
        return fail();
    }
    if (const char* name = SDL_GetRendererName(sdlRenderer_)) {
        logInfo("renderer: {}", name);
    }
    rendererReady_ = true;
    benchStage("font+atlas");

    // A configured width/height below the usable minimum (or a font that grew
    // the grid) must not leave a sliver: record the minimum and grow the
    // window before the grid is measured.
    {
        const WindowSize min = minimumWindowSize();
        WindowController::enforceMinimumContentSize(window_, min.w, min.h);
        logInfo("window: resize minimum {}x{} points", min.w, min.h);
    }

    int windowW = cfg_.window.widthPx;
    int windowH = cfg_.window.heightPx;
    if (!SDL_GetWindowSize(window_, &windowW, &windowH)) {
        logWarn("SDL_GetWindowSize failed: {}", SDL_GetError());
    }
    computeGrid(windowW, windowH);

    // Start the renderer's logical size at the grid-fitted size the window
    // settles on, not at the requested creation size: the show animation keeps
    // the logical size fixed and scales the content with the window, so this is
    // what the first frame must be laid out for.
    int contentW = 0;
    int contentH = 0;
    contentSize(&contentW, &contentH);
    updateLogicalPresentation(contentW, contentH);

    // The prewarmed session was created at a provisional 100x30 grid before
    // the font metrics existed. Parse any prompt output the shell already
    // produced at that width before resizing the engine and the PTY: bytes
    // generated for 100 columns would otherwise wrap when fed after the
    // resize (zsh's PROMPT_SP reverse `%` marker leaves a stray first line).
    if (!tabs_.empty()) {
        for (const auto& [paneId, session] : tabs_[0]->sessions) {
            (void)paneId;
            if (session->drainPendingOutput().firstOutput) {
                noteShellPrompt();
            }
        }
        resizePanes();
    }
    benchStage("engine");

    auto started = io_.start();
    if (!started) {
        logError("io thread failed to start: {}",
                 started.error().message.c_str());
        return fail();
    }
    ioStarted_ = true;

    platform_ = createPlatform();
    if (!platform_) {
        logError("platform layer unavailable");
        return fail();
    }
    platform_->attachWindow(window_);
    const PlatformCapabilities caps = platform_->capabilities();
    alwaysOnTopSupported_ = caps.alwaysOnTop;
    nativeWindowChrome_ = caps.windowChrome;
    logInfo("platform: hotkey={} screenBounds={} activateApp={} pollEvents={} "
            "windowChrome={} audibleBell={} tray={} notifications={} "
            "nativePlacement={} alwaysOnTop={} compositorMove={} layerShell={} "
            "globalShortcutsPortal={} xdgActivation={}",
            caps.hotkey, caps.screenBounds, caps.activateApp, caps.pollEvents,
            caps.windowChrome, caps.audibleBell, caps.tray, caps.notifications,
            caps.nativePlacement, caps.alwaysOnTop, caps.compositorMove,
            caps.layerShell, caps.globalShortcutsPortal, caps.xdgActivation);
    warnIfAudibleUnavailable();
    wc_.setAlwaysOnTopSupported(alwaysOnTopSupported_);
    // Settings is a transient child on Wayland; creating it must not call the
    // rejected SDL_SetWindowPosition there.
    settings_.setNativePlacementSupported(caps.nativePlacement);
    if (alwaysOnTopSupported_) {
        if (!SDL_SetWindowAlwaysOnTop(window_, cfg_.window.alwaysOnTop)) {
            logWarn("SDL_SetWindowAlwaysOnTop failed: {}", SDL_GetError());
        }
    } else if (cfg_.window.alwaysOnTop) {
        logInfo("window: [window] always_on_top is ignored on this platform");
    }
    // The tab-bar drag is enabled where the window can follow the pointer:
    // native placement positions it directly, Wayland hands the move to the
    // compositor after the same 4 pt threshold. The callback re-reads the
    // capabilities each time because a Wayland seat can appear or disappear
    // while the process is running.
    settings_.setWindowMoveCallback(
        [this](SDL_Window* win) -> SettingsWindow::WindowDragMode {
            if (!platform_) return SettingsWindow::WindowDragMode::Disabled;
            const PlatformCapabilities current = platform_->capabilities();
            if (current.compositorMove) {
                if (platform_->startWindowMove(win)) {
                    logDebug("settings: compositor xdg_toplevel.move");
                    return SettingsWindow::WindowDragMode::Compositor;
                }
                logDebug("settings: compositor move unavailable");
                return SettingsWindow::WindowDragMode::Disabled;
            }
            if (current.nativePlacement) {
                return SettingsWindow::WindowDragMode::Application;
            }
            return SettingsWindow::WindowDragMode::Disabled;
        });

    if (!wc_.init(window_, cfg_.window)) {
        logError("window controller init failed");
        return fail();
    }
    // Now that the window probes (window alpha) and the renderer probe
    // (custom blend) are known, hand the full capability set to the panel.
    settings_.setCapabilities(settingsCapabilities());
    wc_.setScreenBoundsProvider([this] {
        return platform_ ? platform_->activeScreenUsableBounds() : Rect{};
    });
    wc_.setUserRectScreenProvider([this](const Rect& pin) {
        return platform_ ? platform_->usableBoundsForRect(pin) : Rect{};
    });

    wc_.setContentSize(contentW, contentH);
    applyWindowChrome();

    registerHotkey();

    std::string err;
    if (!single_.listen(SingleInstance::defaultPath(), &err)) {
        logWarn("single-instance channel unavailable ({}); "
                "`popterm --toggle` will not reach this instance",
                err.c_str());
    }
    benchStage("ipc+hotkey");
    trayPending_ = caps.tray;

    // Wake SDL's event wait from the IPC, PTY and platform descriptors. The
    // SDL event type is private to this loop; handleEvent ignores it and the
    // wait itself is just the wake-up.
    wakeEventType_ = SDL_RegisterEvents(1);
    if (wakeEventType_ == 0 || wakeEventType_ == static_cast<Uint32>(-1)) {
        logError("SDL_RegisterEvents failed: {}", SDL_GetError());
        return fail();
    }
    if (auto started = eventWake_.start([this] {
            SDL_Event wake{};
            wake.type = wakeEventType_;
            (void)SDL_PushEvent(&wake);
        });
        !started) {
        logError("event wake failed to start: {}",
                 started.error().message.c_str());
        return fail();
    }

    if (auto host = createUpdateHost()) {
        updateService_ = std::make_unique<UpdateService>(
            std::move(host), POPTERM_VERSION,
            [this](const UpdateUiState& state) {
                settings_.setUpdateState(state);
                updateTrayUpdateLabel();
            });
        updateService_->setWake([this]() {
            SDL_Event wake{};
            wake.type = wakeEventType_;
            (void)SDL_PushEvent(&wake);
        });
        applyUpdateConfig();
        settings_.setUpdateState(updateService_->state());
    }

    wc_.onShown = [this]() {
        logDebug("window: shown");
        if (TerminalSession* tab = activeSession()) {
            tab->engine().markAllDirty();
        }
        resetCursorBlink();
        dirty_ = true;
        syncTextInput();
        std::string token = std::move(pendingPopupActivationToken_);
        pendingPopupActivationToken_.clear();
        if (settingsOpen_) return;
        if (!attemptActivation(window_, token) && !token.empty()) {
            pendingPopupActivationToken_ = std::move(token);
        }
    };
    wc_.onHidden = [this]() {
        logDebug("window: hidden");
        pendingPopupActivationToken_.clear();
        pendingSettingsActivationToken_.clear();
        // The controller already dropped any queued show when the hide began;
        // this clears UI state that belonged to the visible window. Run the
        // same bookkeeping as the hide start again: an event that arrived
        // during the hide animation must not leave a live search, link or
        // selection drag behind.
        clearWindowUiState();
        closeContextMenu();
        closeSettings(false);
    };

    switch (coldStartActivationTarget(initialCommand)) {
        case ActivationTarget::Settings:
            // The popup is only the live-preview backdrop behind the panel;
            // the cold-start token belongs to the settings window.
            noteShowRequest();
            showWindow();
            openSettings(activationToken);
            break;
        case ActivationTarget::Popup:
            noteShowRequest();
            showWindow(activationToken);
            break;
        case ActivationTarget::None:
            break;
    }

    // The shell is already running (M0 always prewarms): config.prewarm only
    // decides whether that would happen lazily on first show in later phases.

    running_ = true;
    bool firstTurn = true;
    while (running_) {
        // Hidden idle waits indefinitely: IPC, PTY output, hotkey and tray
        // descriptors are watched by eventWake_ and push a user event that
        // wakes SDL. Timed work (animation frames, deadlines) contributes a
        // computed timeout; there is no periodic hidden poll and no 1 ms
        // prompt spin. The first turn runs with timeout 0 so deferred startup
        // work (tray setup) executes before the loop can block.
        const uint64_t waitNowMs = SDL_GetTicks();
        const Sint32 timeout =
            firstTurn ? 0 : loopWaitTimeoutMs(waitNowMs);
        firstTurn = false;
        if (timeout != 0) eventWake_.watch(loopWakeFds());

        SDL_Event event;
        const bool gotEvent = timeout < 0 ? SDL_WaitEvent(&event)
                                          : SDL_WaitEventTimeout(&event, timeout);
        eventWake_.relax();
        if (gotEvent) {
            do {
                handleEvent(event);
            } while (SDL_WaitEventTimeout(&event, 0));
        }
        if (pendingWindowMove_) {
            pendingWindowMove_ = false;
            if (input_.windowMoveStarted()) beginWindowMove();
        }
        // The whole batch is in now, so a focus transfer between the terminal
        // and the settings window has both halves; only a loss with neither
        // window focused starts the hide countdown.
        if (focusHidePending_) evaluateFocusLoss(SDL_GetTicks());
        // The tab-bar drag follows the pointer by sampling, so a missing or
        // sparse motion stream cannot freeze the window under the cursor.
        tickWindowMove();

        single_.poll([this](std::string_view command,
                            std::string_view activationToken) {
            handleCommand(command, activationToken);
        });

        // Drain the wake pipe before moving chunks out: a chunk queued after
        // the swap writes a fresh wake byte, so no wake can be swallowed.
        io_.drainWake();
        io_.pump(
            [this](const IoThread::ChannelPtr& channel, std::string_view data) {
                TerminalSession* session = sessionForChannel(channel);
                if (!session) return;
                if (!session->gotOutput()) {
                    session->markGotOutput();
                    noteShellPrompt();
                }
                session->feed(data);
                noteMemoryActivity();
                const int tabIndex = tabIndexForChannel(channel);
                if (tabIndex >= 0 && static_cast<size_t>(tabIndex) == active_) {
                    dirty_ = true;
                    // New output may append lines (or trim scrollback) under
                    // an open search; refresh its absolute rows before the
                    // next frame builds highlights. Only the focused pane's
                    // history feeds the search.
                    if (searchOpen_ && session == activeSession()) {
                        searchDirty_ = true;
                    }
                }
            },
            [this](const IoThread::ChannelPtr& channel, int status) {
                (void)status;  // the I/O thread only knows "hung up"
                const int tabIndex = tabIndexForChannel(channel);
                if (tabIndex < 0) return;  // already closed (e.g. by the user)
                const int paneId = paneIdForChannel(channel);
                Tab& tab = *tabs_[static_cast<size_t>(tabIndex)];
                TerminalSession* session = tab.session(paneId);
                if (!session) return;
                // The child usually exited by the time its pty reports EOF;
                // report the real code when it can be reaped, otherwise say
                // "ended" instead of fabricating a status.
                const int exitCode = session->pty().tryReap();
                if (exitCode >= 0) {
                    logInfo("pty session {} ended (status {})", channel->id(),
                            exitCode);
                } else {
                    logInfo("pty session {} ended", channel->id());
                }
                const bool lastPane = tab.sessions.size() <= 1;
                const bool lastTab = tabs_.size() == 1;
                if (lastPane && lastTab && cfg_.quitOnShellExit) {
                    logInfo("shell exited; quitting (app.quit_on_shell_exit)");
                    running_ = false;
                    return;
                }
                if (lastPane && lastTab) {
                    // The popup has no shell left: close it like a terminal
                    // window and start a fresh one the next time it is
                    // summoned.
                    logInfo("shell exited; popup hidden (hotkey = new shell, "
                            "--quit = stop the resident process)");
                }
                closePane(static_cast<size_t>(tabIndex), paneId);
            });

        // New output can evict scrollback rows under a live selection. Apply
        // the monotonic eviction delta before the next input event or frame
        // reads the absolute rows.
        syncSelectionWithEngine();

        // Retry input queued when a pty master was full. Empty queues cost
        // one comparison; a non-empty queue is retried on the next loop turn,
        // which waits at most 16 ms while writes are pending.
        // The master fd is owned by this thread, and Pty is not thread-safe.
        for (const std::unique_ptr<Tab>& tab : tabs_) {
            for (auto& [paneId, session] : tab->sessions) {
                session->flushWrites();
            }
        }

        const uint64_t nowMs = SDL_GetTicks();
        bool rang = false;
        for (const std::unique_ptr<Tab>& tab : tabs_) {
            for (auto& [paneId, session] : tab->sessions) {
                if (session->engine().takeBellCount() > 0) rang = true;
            }
        }
        if (rang) handleBell(nowMs);
        // The engines queued OSC 9 / OSC 777 notifications while the feeds
        // above ran; hand them to the platform in the same frame.
        drainNotifications(nowMs);
        syncTitle();

        // Do not reap here: waitpid() consumes the status that the IoThread
        // hangup callback needs for its log line, and clearing pid_ would leave
        // terminate() unable to signal the process group. Exit events close
        // tabs; cleanup()/terminate() remain responsible for reaping.

        if (platform_) platform_->pollEvents();
        if (updateService_) updateService_->tick();

        tickAttention(nowMs);
        // A drag held above/below the grid scrolls one line every 50 ms and
        // pins the moving end to the edge. The 16 ms loop tick only decides
        // when a scheduled autoscroll is due.
        tickSelectionAutoscroll(nowMs);
        tickRailHover(nowMs);
        // Output can invalidate the search highlights faster than the
        // throttle allows. Refresh here (not only in renderFrame) so the
        // loop's own tick guarantees a deferred refresh happens even when
        // the last chunk did not schedule another repaint.
        if (searchOpen_ && searchDirty_ && !searchQuery_.empty() &&
            nowMs >= searchRefreshEarliestMs_) {
            refreshSearchMatches(true);
        }
        const TerminalSession* activeTabPtr = activeSession();
        // A queued show must not resurrect the popup after its last shell
        // closed; the controller's tick owns the prompt wait and the
        // focus-loss deadline.
        if (!activeTabPtr) wc_.cancelPendingShow();
        presentationFrame_ = wc_.tick(nowMs,
                                      activeTabPtr && activeTabPtr->gotOutput());
        if (benchEnabled_ && presentationFrame_.becameHidden) {
            logInfo("bench: window hidden");
        }
        // The resize snap waits for the drag to settle; during a transition
        // the platform is already changing the size, so check again shortly.
        if (resizeSnapDeadlineMs_) {
            if (wc_.isAnimating()) {
                resizeSnapDeadlineMs_ = nowMs + kResizeSnapRetryMs;
            } else if (nowMs >= *resizeSnapDeadlineMs_) {
                snapResizeToCells();
            }
        }
        if (wc_.takeHideDue()) {
            // hideWindow() closes the settings window, so it cannot outlive
            // the popup it belongs to.
            hideWindow();
        }
        tickPendingActivation();

        const bool onScreen = wc_.isVisible() || wc_.isAnimating();
        updateTextInputArea();
        if (onScreen && wc_.isVisible() && focused_ && activeTabPtr &&
            activeTabPtr->engine().modes().cursorBlink) {
            if (nowMs >= blinkNextMs_) {
                cursorOn_ = !cursorOn_;
                blinkNextMs_ = nowMs + 500;
                dirty_ = true;
            }
        } else {
            cursorOn_ = true;
            blinkNextMs_ = nowMs + 500;
        }

        const bool wantFrame = onScreen && (dirty_ || wc_.isAnimating());
        if (wantFrame &&
            (!paceFrames_ || SDL_GetTicks() >= nextPresentMs_)) {
            renderFrame();
        }
        // The settings window is an independent surface; it keeps presenting
        // even when the popup is mid-hide or already gone.
        if (settingsOpen_) renderSettingsFrame();

        // A hidden cold start has no first frame to wait for; arm the
        // update-check delay on its first idle turn so background checks still
        // run before the popup is first summoned.
        if (!updateAutoCheckArmed_ &&
            (renderedFirstFrame_ || (!onScreen && !wc_.isPendingShow()))) {
            updateAutoCheckArmed_ = true;
            if (updateService_) updateService_->notifyFirstFrameShown();
        }

        // The tray is not needed to paint. Wait for the first presented frame;
        // a hidden start has nothing to paint (no show queued), so the first
        // idle turn is enough there and the menu is never late. A show queued
        // behind the shell prompt keeps the tray pending until that render.
        if (trayPending_ &&
            (renderedFirstFrame_ || (!onScreen && !wc_.isPendingShow()))) {
            trayPending_ = false;
            const int64_t trayStart = benchEnabled_ ? steadyNs() : 0;
            setupTray();
            if (benchEnabled_ && trayStart != 0) {
                logInfo("bench: tray setup {:.1f} ms",
                        static_cast<double>(steadyNs() - trayStart) / 1e6);
            }
        }

        // Hidden idle turns only: reclaim after settings close, scrollback
        // clear, hidden output bursts or a long hidden stretch. The policy is
        // never due while visible/animating/pending-show/settings-open, so the
        // show and first-frame path pays nothing.
        tickMemoryReclaim(nowMs);

        if (benchEnabled_ && showRequestNs_ != 0 &&
            wc_.visibility() == Visibility::Visible) {
            logInfo("bench: show -> fully visible {:.1f} ms",
                    static_cast<double>(steadyNs() - showRequestNs_) / 1e6);
            showRequestNs_ = 0;
        }
    }

    logInfo("popterm: shutting down");
    cleanup();
    return 0;
}

void App::Impl::cleanup() {
    // One-shot latch: run() calls this before returning so resources die at a
    // known point; ~Impl() calls it as the backstop. The second call must not
    // reach SDL_Quit, ChildReaper::stop() or any already-destroyed object, so
    // it returns here instead of relying on each stage being idempotent.
    if (cleaned_) return;
    cleaned_ = true;
    cancelMemoryReclaimTimer();
    logDebug("cleanup: {} tab(s)", tabs_.size());

    // Stop the descriptor waiter before its sources or SDL go away.
    eventWake_.stop();

    // Break the tray callbacks first: a menu action that fires while the rest
    // of the App is being torn down must be a no-op. The tray object itself is
    // owned by the platform and released further down.
    if (platform_) {
        if (ITray* tray = platform_->tray(); tray) {
            tray->setActions({});
            tray->setVisible(false);
        }
    }

    // Tear the ImGui context down before the SDL window/renderer it borrows.
    updateService_.reset();
    settings_.shutdown();
    if (ioStarted_) {
        io_.stop();
        ioStarted_ = false;
    }
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        for (auto& [paneId, session] : tab->sessions) session->close();
    }
    tabs_.clear();
    // Every tab shell was handed to the reaper above. stop() gives pending
    // SIGKILLs their grace (bounded), force-kills the rest and reaps them;
    // its waitpid(-1) loop also collects children that exited on their own.
    ChildReaper::instance().stop();
    active_ = 0;
    wc_.shutdown();
    if (rendererReady_) {
        renderer_.shutdown();
        rendererReady_ = false;
    }
    single_.close();
    platform_.reset();

    // System cursors belong to SDL; restore the stock cursor before releasing
    // them and calling SDL_Quit.
    if (pointerCursor_ || ewCursor_ || nsCursor_) {
        SDL_SetCursor(SDL_GetDefaultCursor());
    }
    if (pointerCursor_) {
        SDL_DestroyCursor(pointerCursor_);
        pointerCursor_ = nullptr;
    }
    if (ewCursor_) {
        SDL_DestroyCursor(ewCursor_);
        ewCursor_ = nullptr;
    }
    if (nsCursor_) {
        SDL_DestroyCursor(nsCursor_);
        nsCursor_ = nullptr;
    }
    hoverCursor_ = HoverCursor::Default;

    if (window_) suspendTextInput();
    if (sdlRenderer_) {
        SDL_DestroyRenderer(sdlRenderer_);
        sdlRenderer_ = nullptr;
    }
    if (window_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    if (sdlInitialized_) {
        SDL_Quit();
        sdlInitialized_ = false;
    }
    dirty_ = false;
}

void App::Impl::checkSdl(bool ok, bool& warned, const char* what) {
    if (ok || warned) return;
    warned = true;
    logWarn("{} failed: {}", what, SDL_GetError());
}

// ---------------------------------------------------------------------------
// Tabs
// ---------------------------------------------------------------------------

Tab* App::Impl::activeTabModel() {
    return active_ < tabs_.size() ? tabs_[active_].get() : nullptr;
}

const Tab* App::Impl::activeTabModel() const {
    return active_ < tabs_.size() ? tabs_[active_].get() : nullptr;
}

TerminalSession* App::Impl::activeSession() {
    Tab* tab = activeTabModel();
    return tab ? tab->focusedSession() : nullptr;
}

const TerminalSession* App::Impl::activeSession() const {
    const Tab* tab = activeTabModel();
    return tab ? tab->focusedSession() : nullptr;
}

VTermEngine& App::Impl::engine() { return activeSession()->engine(); }

int App::Impl::tabIndexById(int id) const {
    for (size_t i = 0; i < tabs_.size(); ++i) {
        if (tabs_[i]->id == id) return static_cast<int>(i);
    }
    return -1;
}

// Routing key for the I/O thread: compare the registration handle itself, so
// an id that was reused by a new pane can never receive the old pane's bytes.
TerminalSession* App::Impl::sessionForChannel(
    const IoThread::ChannelPtr& channel) {
    if (!channel) return nullptr;
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        for (const auto& [paneId, session] : tab->sessions) {
            if (session->channel() == channel) return session.get();
        }
    }
    return nullptr;
}

int App::Impl::tabIndexForChannel(const IoThread::ChannelPtr& channel) const {
    if (!channel) return -1;
    for (size_t i = 0; i < tabs_.size(); ++i) {
        for (const auto& [paneId, session] : tabs_[i]->sessions) {
            if (session->channel() == channel) return static_cast<int>(i);
        }
    }
    return -1;
}

int App::Impl::paneIdForChannel(const IoThread::ChannelPtr& channel) const {
    if (!channel) return 0;
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        for (const auto& [paneId, session] : tab->sessions) {
            if (session->channel() == channel) return paneId;
        }
    }
    return 0;
}

// The focused shell's directory: first what the process table reports for its
// pid (the shell's own chdir calls), then the last OSC 7 report for shells
// whose process directory is unreadable. The resolver checks that the winner
// is an existing directory, so a deleted directory falls through to the next
// level and then to $HOME.
std::string App::Impl::inheritedDirectory() {
    TerminalSession* session = activeSession();
    if (!session) return {};
    const std::string process =
        platform_ ? platform_->processCwd(session->pty().pid()) : std::string{};
    return resolveInheritedDirectory(process,
                                     session->engine().workingDirectory());
}

// Spawns a shell and its engine. The first tab does this before SDL_Init so
// the shell can warm up while SDL and the window are created. `cwd` is the
// directory inherited from the focused pane (empty: the PTY falls back to
// $HOME); the prewarmed first shell has nothing to inherit from.
std::unique_ptr<TerminalSession> App::Impl::newSession(int cols, int rows,
                                                       std::string cwd) {
    // Ids and labels are consumed even when creation fails, so a failed spawn
    // never makes a later pane reuse a number the user already saw.
    const int id = nextPaneId_++;
    const int number = nextShellNumber_++;

    TerminalSessionOptions options;
    options.pty.shell = cfg_.shell;
    options.pty.cwd = std::move(cwd);
    options.pty.cols = cols;
    options.pty.rows = rows;
    options.cols = cols;
    options.rows = rows;
    options.scrollbackBytes = cfg_.scrollbackBytes;
    options.cursorShape = cfg_.cursorShape;
    options.cursorBlink = cfg_.cursorBlink;
    options.optionKeyMode =
        resolveOptionKeyMode(kIsMacOS, cfg_.macOptionAsMeta);
    options.clipboardWrite = clipboard_.writer();
    options.clipboardRead = clipboard_.reader();
    options.osc52Mode = cfg_.osc52;

    logDebug("session {}: spawning shell '{}' at {}x{}", id,
             options.pty.shell.empty() ? "$SHELL" : options.pty.shell.c_str(),
             cols, rows);

    auto created = TerminalSession::create(id, number, options, io_);
    if (!created) {
        logError("terminal session {} create failed: {}", id,
                 created.error().message.c_str());
        return nullptr;
    }
    std::unique_ptr<TerminalSession> session = std::move(*created);
    // Image placements are sized in cells; the grid is the best metric the app
    // has until the next computeGrid().
    session->engine().setCellPixelSize(std::max(1, grid_.cellW),
                                       std::max(1, grid_.cellH));
    return session;
}

std::unique_ptr<Tab> App::Impl::makeTab(
    std::unique_ptr<TerminalSession> session) {
    auto tab = std::make_unique<Tab>();
    tab->id = nextTabId_++;
    const int paneId = session->id();
    tab->tree = PaneTree(paneId);
    tab->sessions.emplace(paneId, std::move(session));
    tab->focused = paneId;
    tab->focusHistory.push_back(paneId);
    return tab;
}

// New tab from a bar click or a shortcut: create a single-pane tab, attach it
// and switch to it.
void App::Impl::addTab() {
    // The current tab's focused pane is still active here: the new shell
    // starts where the user is working now.
    std::unique_ptr<TerminalSession> session =
        newSession(std::max(2, grid_.cols), std::max(2, grid_.rows),
                   inheritedDirectory());
    if (!session) return;

    TerminalSession* previous = activeSession();
    if (focused_ && previous) {
        previous->engine().focusEvent(false);
    }
    tabs_.push_back(makeTab(std::move(session)));
    active_ = tabs_.size() - 1;
    clearSelection();
    clearHoverLink();
    closeContextMenu();
    closeSearch(false);
    resetTextInputContext();
    clearTabBarHover();
    resetClickState();
    resetCursorBlink();
    updateWindowMinimum();
    refreshPaneLayouts();
    resizePanes();
    if (focused_) {
        if (TerminalSession* current = activeSession()) {
            current->engine().focusEvent(true);
        }
    }
    revealTabInBar(tabs_[active_]->id);
    dirty_ = true;
    logInfo("tab {} created (shell {})", tabs_[active_]->id,
            tabs_[active_]->focusedSession()->number());
}

void App::Impl::releaseTabGraphics(Tab& tab) {
    for (auto& [paneId, session] : tab.sessions) {
        (void)paneId;
        if (!session) continue;
        renderer_.releaseImagesFor(&session->engine());
        session->engine().releaseGraphics();
    }
}

void App::Impl::closeTab(size_t index) {
    if (index >= tabs_.size()) return;
    // Closing a tab shifts indices; a drag tied to the old index must stop.
    cancelDividerDrag();
    Tab& tab = *tabs_[index];
    const int id = tab.id;
    const bool wasActive = index == active_;

    if (focused_ && wasActive) {
        if (TerminalSession* session = tab.focusedSession()) {
            session->engine().focusEvent(false);
        }
    }

    // Release image buffers and their GPU textures before the sessions go.
    releaseTabGraphics(tab);
    // Engine shutdown, detach from the I/O thread, hang up and reap every
    // shell: erasing the tab must not leave a zombie behind.
    for (auto& [paneId, session] : tab.sessions) session->close();
    tab.sessions.clear();
    tabs_.erase(tabs_.begin() + static_cast<std::ptrdiff_t>(index));

    if (tabs_.empty()) {
        active_ = 0;
    } else if (index < active_) {
        --active_;
    } else if (index == active_) {
        active_ = std::min(active_, tabs_.size() - 1);
    }

    syncFocusedGrid();
    // The resize floor follows the surviving active tab.
    if (!tabs_.empty()) updateWindowMinimum();
    // Closing a background tab does not change the active IME context.
    if (wasActive) resetPaneUiState();
    clearTabBarHover();
    dirty_ = true;
    logInfo("tab {} closed ({} remaining)", id, tabs_.size());

    if (tabs_.empty()) {
        // No shell left to show: hideWindow() also drops a queued prompt-wait
        // show, so an empty popup cannot reappear.
        tabBarScroll_ = 0;
        tabBarMaxScroll_ = 0;
        closeSettings(false);
        windowTitle_ = "popterm";
        if (window_) SDL_SetWindowTitle(window_, "popterm");
        hideWindow();
    } else {
        revealTabInBar(tabs_[active_]->id);
        if (focused_ && wasActive) {
            TerminalSession* current = activeSession();
            if (current) current->engine().focusEvent(true);
        }
    }
}

void App::Impl::closePane(size_t tabIndex, int paneId) {
    if (tabIndex >= tabs_.size()) return;
    Tab& tab = *tabs_[tabIndex];
    TerminalSession* session = tab.session(paneId);
    if (!session) return;

    // A background pane can exit mid-drag; the tree change invalidates the
    // split the drag is tied to.
    cancelDividerDrag();

    // The last pane takes the tab with it. close() is idempotent, so a shell
    // that already hung up (the I/O exit path) is fine here.
    if (tab.sessions.size() <= 1) {
        closeTab(tabIndex);
        return;
    }

    // Losing the zoomed pane ends the zoom; the remaining panes go back to the
    // split layout below (the final refresh/resize covers them).
    if (tab.zoomedPaneId == paneId) tab.zoomedPaneId = 0;

    const bool wasActive = tabIndex == active_;
    const bool wasFocused = tab.focused == paneId;
    // A background tab's shell can exit without owning the window's focus.
    if (focused_ && wasActive && wasFocused) {
        session->engine().focusEvent(false);
    }
    renderer_.releaseImagesFor(&session->engine());
    session->engine().releaseGraphics();
    session->close();
    tab.sessions.erase(paneId);
    const int sibling = tab.tree.removeLeaf(paneId);

    if (wasFocused) {
        int next = tab.previousFocus();
        if (next == 0) next = sibling;
        if (next == 0) next = tab.tree.firstLeaf();
        tab.noteFocus(next);
    }
    if (tab.sessions.empty()) {
        closeTab(tabIndex);
        return;
    }

    // The pane's chrome, selection, search and hover no longer exist. These
    // are window-level state, so a background tab's exit must not touch them.
    if (wasActive && wasFocused) {
        resetPaneUiState();
    }
    if (focused_ && wasActive && wasFocused) {
        if (TerminalSession* current = tab.focusedSession()) {
            current->engine().focusEvent(true);
        }
    }
    updateWindowMinimum();
    refreshPaneLayouts();
    resizePanes();
    dirty_ = true;
    logInfo("pane {} closed ({} pane{} in tab {})", paneId,
            tab.sessions.size(), tab.sessions.size() == 1 ? "" : "s",
            tab.id);
}

void App::Impl::splitFocusedPane(SplitAxis axis) {
    Tab* tab = activeTabModel();
    if (!tab) return;
    // Splitting the whole content area would measure the zoomed slot, and the
    // restored layout would then disagree with the new PTY sizes. Leave zoom
    // first, then split with the pane's real share of the tab.
    if (tab->zoomedPaneId != 0) {
        tab->zoomedPaneId = 0;
        refreshPaneLayouts();
        resizePanes();
    }
    const PaneSlot* slot = focusedSlot();
    if (!slot) return;
    const PaneSplitPreview preview =
        splitPreview(tab->layout, tab->focused, axis, kPaneMinCols,
                     kPaneMinRows);
    if (!preview.ok) {
        logInfo("split refused: pane {} has {}x{} cells", tab->focused,
                slot->cols, slot->rows);
        return;
    }

    std::unique_ptr<TerminalSession> session =
        newSession(preview.cols, preview.rows, inheritedDirectory());
    if (!session) return;
    const int newPaneId = session->id();
    if (!tab->tree.splitLeaf(tab->focused, axis, newPaneId)) {
        session->close();
        return;
    }

    TerminalSession* previous = tab->focusedSession();
    if (focused_ && previous) previous->engine().focusEvent(false);
    tab->sessions.emplace(newPaneId, std::move(session));
    tab->noteFocus(newPaneId);

    resetPaneUiState();
    updateWindowMinimum();
    refreshPaneLayouts();
    resizePanes();
    if (focused_) {
        if (TerminalSession* current = tab->focusedSession()) {
            current->engine().focusEvent(true);
        }
    }
    dirty_ = true;
    logInfo("pane {} split ({}); new pane {} at {}x{}",
            previous ? previous->id() : 0,
            axis == SplitAxis::Columns ? "right" : "down", newPaneId,
            preview.cols, preview.rows);
}

void App::Impl::resizeFocusedPane(PaneDirection dir) {
    Tab* tab = activeTabModel();
    if (!tab) return;
    // A zoomed pane has no visible divider, so a resize would only rewrite
    // split ratios the user cannot see. Leave the tree alone.
    if (tab->zoomedPaneId != 0) return;
    int w = 0;
    int h = 0;
    if (!window_ || !SDL_GetWindowSize(window_, &w, &h)) {
        w = grid_.contentWidth();
        h = grid_.contentHeight();
    }
    const PaneLayoutContext ctx = paneLayoutContext(w, h);
    if (!tab->tree.resizePane(tab->focused, dir, ctx)) return;
    const char* direction = "left";
    switch (dir) {
        case PaneDirection::Right: direction = "right"; break;
        case PaneDirection::Up: direction = "up"; break;
        case PaneDirection::Down: direction = "down"; break;
        case PaneDirection::Left: break;
    }
    logDebug("pane {} resized {}", tab->focused, direction);
    relayoutPanes(w, h);
    resizePanes();
    // The pane was re-wrapped: absolute rows in the old grid no longer
    // describe the same text, so the selection is dropped instead of mapped.
    clearSelection();
    dirty_ = true;
}

void App::Impl::focusPane(int paneId) {
    Tab* tab = activeTabModel();
    if (!tab || paneId == tab->focused) return;
    TerminalSession* next = tab->session(paneId);
    if (!next) return;

    // Keyboard focus must never land on a pane hidden behind the zoomed one:
    // leave zoom first, then hand over the focus.
    if (tab->zoomedPaneId != 0 && tab->zoomedPaneId != paneId) {
        tab->zoomedPaneId = 0;
        refreshPaneLayouts();
        resizePanes();
    }

    logDebug("pane focus: {} -> {} (tab {})", tab->focused, paneId, tab->id);

    TerminalSession* previous = tab->focusedSession();
    if (focused_ && previous) previous->engine().focusEvent(false);
    tab->noteFocus(paneId);
    syncFocusedGrid();
    resetPaneUiState();
    if (focused_) next->engine().focusEvent(true);
    dirty_ = true;
}

// Pane zoom is pure session state: one pane id per tab, no config write. The
// window frame and the tab's split ratios stay untouched; only the cached
// layout and the visible panes' PTY sizes follow. Repeating the chord restores
// the split layout and resizes every pane to its current share.
void App::Impl::togglePaneZoom() {
    Tab* tab = activeTabModel();
    if (!tab) return;
    if (tab->zoomedPaneId != 0) {
        tab->zoomedPaneId = 0;
    } else {
        // A single pane already fills the tab; flipping the label there would
        // only be a state change with nothing to show for it.
        if (tab->tree.paneCount() < 2 || !tab->focusedSession()) {
            logDebug("pane zoom refused: tab {} has one pane", tab->id);
            return;
        }
        tab->zoomedPaneId = tab->focused;
    }
    // Relayout picks the zoomed or the tree layout per tab, syncFocusedGrid()
    // reads the new cols/rows, and resizePanes() touches only the panes the
    // layout still shows. Hidden panes keep their PTY size, scrollback and
    // screen contents until the zoom ends.
    refreshPaneLayouts();
    resizePanes();
    resetPaneUiState();
    dirty_ = true;
    logInfo("pane zoom {} (tab {}, pane {})",
            tab->zoomedPaneId != 0 ? "on" : "off", tab->id, tab->focused);
}

void App::Impl::activateTab(size_t index) {
    if (index >= tabs_.size() || index == active_) return;

    TerminalSession* previous = activeSession();
    if (focused_ && previous) {
        previous->engine().focusEvent(false);
    }
    // Zoom is a tab-local view of the split layout; leaving the tab restores
    // that layout and resizes the panes that were hidden, matching the spec's
    // "switching tabs exits the zoom".
    if (Tab* leaving = activeTabModel()) {
        if (leaving->zoomedPaneId != 0) {
            leaving->zoomedPaneId = 0;
            refreshPaneLayouts();
            resizePanes();
        }
        // Only the active tab's panes are visible: release the outgoing
        // tab's decoded images and textures instead of keeping them cached
        // behind the hidden tab.
        releaseTabGraphics(*leaving);
    }
    active_ = index;
    logDebug("tab activated: {} (index {}, {} tab(s))", tabs_[index]->id,
             index, tabs_.size());
    syncFocusedGrid();
    // The resize floor follows the newly active tab's pane tree.
    updateWindowMinimum();
    resetPaneUiState();
    clearTabBarHover();
    if (focused_) {
        TerminalSession* current = activeSession();
        if (current) current->engine().focusEvent(true);
    }
    revealTabInBar(tabs_[active_]->id);
    dirty_ = true;
}

// Drag-reorder is a pure array move. Ids stay with their tabs, so the active
// tab and every pane keep their identity; only the index that names the
// active tab changes. Nothing here touches PTYs, focus or the config.
void App::Impl::reorderTab(size_t source, size_t target) {
    if (source >= tabs_.size() || target >= tabs_.size() ||
        source == target) {
        return;
    }
    const int activeId = active_ < tabs_.size() ? tabs_[active_]->id : 0;
    const int movedId = tabs_[source]->id;
    if (!moveItem(tabs_, source, target)) return;
    if (activeId != 0) {
        const int index = tabIndexById(activeId);
        if (index >= 0) active_ = static_cast<size_t>(index);
    }
    // Hover and press state still describe the old rectangles.
    clearTabBarHover();
    // Keep the tab the user just dropped inside the viewport; the row may
    // have been scrolled when the drag started.
    revealTabInBar(movedId);
    dirty_ = true;
    logInfo("tab {} moved to index {} ({} tab(s))", movedId, target,
            tabs_.size());
}

// The popup may outlive its last shell: create a fresh tab on the next summon.
// There is no pane left to inherit a directory from.
bool App::Impl::ensureTab() {
    if (!tabs_.empty()) return true;
    std::unique_ptr<TerminalSession> session =
        newSession(std::max(2, grid_.cols), std::max(2, grid_.rows), {});
    if (!session) return false;
    tabs_.push_back(makeTab(std::move(session)));
    active_ = 0;
    tabBarScroll_ = 0;
    tabBarMaxScroll_ = 0;
    resetCursorBlink();
    updateWindowMinimum();
    refreshPaneLayouts();
    resizePanes();
    dirty_ = true;
    logInfo("tab {} created (shell {}, lazy)", tabs_.front()->id,
            tabs_.front()->focusedSession()->number());
    return true;
}

void App::Impl::clearWindowUiState() {
    // The tab row forgets its scroll: the next show starts at the left.
    tabBarScroll_ = 0;
    tabBarMaxScroll_ = 0;
    // A bar/search/link/drag that belonged to the visible window must never
    // keep swallowing keys or own the next pointer event after a hide. The
    // selection text itself is kept; only the live drag and its auto-scroll
    // timer are cancelled.
    closeSearch(false);
    suspendTextInput();
    clearTabBarHover();
    clearHoverLink();
    input_.cancelSelectionDrag();
    stopSelectionAutoscroll();
    cancelWindowMove();
    cancelDividerDrag();
    resetClickState();
    railHoverAnim_.reset();
    // Key releases may never arrive while the window is hidden/focus is lost;
    // stale entries would swallow a later, legitimate release of the same key.
    searchConsumedKeys_.clear();
    releaseCapacity(searchConsumedKeys_);
    // A chord's composed text event may also be lost with the window.
    pendingTextKeys_.clear();
    releaseCapacity(pendingTextKeys_);
}

void App::Impl::hideWindow() {
    logDebug("window: hide requested");
    pendingPopupActivationToken_.clear();
    pendingSettingsActivationToken_.clear();
    // The settings window belongs to the popup; it must not outlive it.
    closeSettings(false);
    // Stale hover would make the next click look like it landed on a visible
    // close cross (and a stale double-click would select the wrong word).
    // Unify the bookkeeping with the toggle/tray hide path.
    clearWindowUiState();
    // The controller also drops a queued prompt-wait show, so its deadline
    // cannot reopen the popup after the user dismissed it.
    wc_.hide();
}

void App::Impl::resetClickState() { input_.resetClickState(); }

void App::Impl::resetPaneUiState() {
    clearSelection();
    clearHoverLink();
    closeContextMenu();
    closeSearch(false);
    resetTextInputContext();
    input_.clearTabBarPress();
    cancelDividerDrag();
    input_.resetClickState();
    input_.clearScrollbarHover();
    input_.clearRailHover();
    railHoverAnim_.reset();
    railManualScrollPx_ = -1;
    railManualAnchorRow_ = -1;
    resetCursorBlink();
}

void App::Impl::resizePanes() {
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        for (const PaneSlot& slot : tab->layout.panes) {
            TerminalSession* session = tab->session(slot.paneId);
            if (!session) continue;
            if (!session->resize(slot.cols, slot.rows)) {
                logWarn("pty resize to {}x{} failed for pane {}", slot.cols,
                        slot.rows, slot.paneId);
            }
        }
    }
}

const PaneSlot* App::Impl::paneSlot(const Tab& tab, int paneId) const {
    for (const PaneSlot& slot : tab.layout.panes) {
        if (slot.paneId == paneId) return &slot;
    }
    return nullptr;
}

const PaneSlot* App::Impl::focusedSlot() const {
    const Tab* tab = activeTabModel();
    return tab ? paneSlot(*tab, tab->focused) : nullptr;
}

GridGeometry App::Impl::paneGeometry(const PaneSlot& slot) const {
    return GridGeometry::forPane(slot.grid.x, slot.grid.y,
                                 std::max(1, renderer_.cellWidth()),
                                 std::max(1, renderer_.cellHeight()),
                                 slot.cols, slot.rows, kPaneRightChromePx);
}

GridGeometry App::Impl::focusedGeometry() const {
    if (const PaneSlot* slot = focusedSlot()) return paneGeometry(*slot);
    return grid_;
}

void App::Impl::syncFocusedGrid() {
    if (const PaneSlot* slot = focusedSlot()) {
        cols_ = slot->cols;
        rows_ = slot->rows;
    } else {
        cols_ = grid_.cols;
        rows_ = grid_.rows;
    }
}

PaneLayoutContext App::Impl::paneLayoutContext(int windowW,
                                               int windowH) const {
    const int pad = std::max(0, cfg_.paddingPx);
    const int bar = std::max(0, tabBarHeight());
    return PaneLayoutContext{
        Rect{pad, pad + bar, std::max(0, windowW - 2 * pad),
             std::max(0, windowH - 2 * pad - bar)},
        std::max(1, renderer_.cellWidth()),
        std::max(1, renderer_.cellHeight()), kPaneMinCols, kPaneMinRows,
        kPaneGutterPx, kPaneRightChromePx};
}

void App::Impl::relayoutPanes(int windowW, int windowH) {
    const PaneLayoutContext ctx = paneLayoutContext(windowW, windowH);
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        // A zoomed pane replaces the tree layout with a single full-content
        // slot. The tab's split ratios stay in the tree untouched, so leaving
        // zoom restores the layout the user had.
        if (tab->zoomedPaneId != 0 && !tab->tree.contains(tab->zoomedPaneId)) {
            tab->zoomedPaneId = 0;  // stale id (pane closed elsewhere)
        }
        tab->layout = tab->zoomedPaneId != 0
                          ? zoomedPaneLayout(tab->zoomedPaneId, ctx)
                          : tab->tree.layout(ctx);
        // Kitty/sixel default placement sizes are in cells; keep every engine
        // in step with the font metrics the renderer actually uses. Existing
        // placements are cleared by the engine's own resize, not here. Hidden
        // panes are absent from the zoomed layout and keep their old metrics.
        for (const PaneSlot& slot : tab->layout.panes) {
            if (TerminalSession* session = tab->session(slot.paneId)) {
                session->engine().setCellPixelSize(ctx.cellW, ctx.cellH);
            }
        }
    }
    syncFocusedGrid();
}

void App::Impl::refreshPaneLayouts() {
    int w = 0;
    int h = 0;
    if (!window_ || !SDL_GetWindowSize(window_, &w, &h)) {
        w = grid_.contentWidth();
        h = grid_.contentHeight();
    }
    relayoutPanes(w, h);
}

PaneLayout App::Impl::unzoomedLayout(const Tab& tab) const {
    int w = 0;
    int h = 0;
    if (!window_ || !SDL_GetWindowSize(window_, &w, &h)) {
        w = grid_.contentWidth();
        h = grid_.contentHeight();
    }
    return tab.tree.layout(paneLayoutContext(w, h));
}

// Width of the renderer's logical coordinate space. Drawing uses this, so
// hit-testing must too: during the show/hide animation the window has a
// different (scaled) size. Falls back to the window's point size when the
// logical presentation is not available yet.
int App::Impl::frameWidth() const {
    if (sdlRenderer_) {
        int lw = 0;
        int lh = 0;
        if (SDL_GetRenderLogicalPresentation(sdlRenderer_, &lw, &lh,
                                             nullptr) &&
            lw > 0) {
            return lw;
        }
    }
    int w = cfg_.window.widthPx;
    int h = 0;
    if (window_ && SDL_GetWindowSize(window_, &w, &h) && w > 0) return w;
    return std::max(1, w);
}

int App::Impl::tabBarHeight() const {
    if (!cfg_.showTabBar) return 0;
    return tabBarHeightFor(std::max(1, renderer_.cellHeight()),
                           cfg_.tabBarHeightPx);
}

void App::Impl::buildTabBar(int windowWidth, TabBarOverlay& bar) {
    bar.height = tabBarHeight();
    if (bar.height <= 0) {
        layoutTabBarInto(bar, windowWidth, 0, 1, 1, {}, 0, 0, false, false);
        tabBarScroll_ = 0;
        tabBarMaxScroll_ = 0;
        return;
    }

    tabInfoScratch_.clear();
    tabInfoScratch_.reserve(tabs_.size());
    for (size_t i = 0; i < tabs_.size(); ++i) {
        const Tab& tab = *tabs_[i];
        const TerminalSession* session = tab.focusedSession();
        TabInfo info;
        info.id = tab.id;
        if (session) {
            info.title =
                session->title().empty()
                    ? std::string(tr(uiLanguage_, "Shell ", "终端 ")) +
                          std::to_string(session->number())
                    : session->title();
        } else {
            info.title = "popterm";
        }
        info.active = i == active_;
        tabInfoScratch_.push_back(std::move(info));
    }
    layoutTabBarInto(bar, windowWidth, bar.height,
                     std::max(1, renderer_.cellWidth()),
                     std::max(1, renderer_.cellHeight()), tabInfoScratch_,
                     input_.hoveredTabId(), input_.hoveredCloseId(),
                     input_.hoverPlus(), input_.hoverGear(), tabBarScroll_);
    // Persist the clamped offset so a resize, a tab close, or a scroll at the
    // end of the row can never leave a stale value behind.
    tabBarScroll_ = bar.scrollOffset;
    const int viewportWidth = std::max(0, bar.viewRight - bar.viewLeft);
    tabBarMaxScroll_ = std::max(0, bar.contentWidth - viewportWidth);
}

void App::Impl::revealTabInBar(int tabId) {
    if (tabBarHeight() <= 0) {
        tabBarScroll_ = 0;
        tabBarMaxScroll_ = 0;
        return;
    }
    TabBarOverlay bar;
    buildTabBar(frameWidth(), bar);
    tabBarScroll_ = tabBarScrollToTab(bar, tabId, tabBarScroll_);
    dirty_ = true;
}

void App::Impl::clearTabBarHover() {
    if (input_.clearTabBarHover()) dirty_ = true;
}

void App::Impl::computeGrid(int windowW, int windowH) {
    // A live resize or a settings apply changes every pane rect; a divider
    // drag tied to the old layout must not continue.
    cancelDividerDrag();
    const PaneSpan span = activeContentSpan();
    grid_ = GridGeometry::compute(windowW, windowH, renderer_.cellWidth(),
                                  renderer_.cellHeight(), cfg_.paddingPx,
                                  tabBarHeight(), span.widthPx, span.heightPx);
    relayoutPanes(windowW, windowH);
}

PaneMinSize App::Impl::activeMinSize() const {
    if (const Tab* tab = activeTabModel(); tab && !tab->tree.empty()) {
        return tab->tree.minSize(kPaneMinCols, kPaneMinRows);
    }
    return PaneMinSize{kPaneMinCols, kPaneMinRows};
}

PaneSpan App::Impl::activeContentSpan() const {
    if (const Tab* tab = activeTabModel(); tab) {
        return tab->tree.contentSpan(kPaneGutterPx, kPaneRightChromePx);
    }
    return {};
}

void App::Impl::updateWindowMinimum() {
    if (!window_) return;
    const WindowSize min = minimumWindowSize();
    WindowController::enforceMinimumContentSize(window_, min.w, min.h);
}

WindowSize App::Impl::minimumWindowSize() const {
    // A popup smaller than a prompt plus one line of output is unusable; the
    // tree's minimum keeps every pane at least that large. Gutter and chrome
    // pixels are on top of the cell minimum: layout subtracts them before
    // counting cells.
    const PaneMinSize min = activeMinSize();
    const PaneSpan span = activeContentSpan();
    WindowSize size = GridGeometry::windowSizeForCells(
        std::max(1, renderer_.cellWidth()),
        std::max(1, renderer_.cellHeight()), cfg_.paddingPx,
        tabBarHeight(), std::max(1, min.cols), std::max(1, min.rows));
    size.w += span.widthPx;
    size.h += span.heightPx;
    return size;
}

WindowSize App::Impl::nearestWindowSize(int w, int h) const {
    const int cellW = std::max(1, renderer_.cellWidth());
    const int cellH = std::max(1, renderer_.cellHeight());
    const int pad = std::max(0, cfg_.paddingPx);
    const int bar = std::max(0, tabBarHeight());
    const PaneMinSize min = activeMinSize();
    const PaneSpan span = activeContentSpan();
    const int cols = std::max(
        min.cols, static_cast<int>(std::lround(
                      static_cast<double>(w - 2 * pad - span.widthPx) / cellW)));
    const int rows = std::max(
        min.rows,
        static_cast<int>(std::lround(
            static_cast<double>(h - 2 * pad - bar - span.heightPx) / cellH)));
    WindowSize size = GridGeometry::windowSizeForCells(cellW, cellH, pad, bar,
                                                       cols, rows);
    size.w += span.widthPx;
    size.h += span.heightPx;
    return size;
}

// A live edge drag leaves the frame at an arbitrary size. Once it settles,
// move to the nearest whole-cell size: rounding (not flooring) keeps the
// window within half a cell of where the user dropped it.
void App::Impl::snapResizeToCells() {
    resizeSnapDeadlineMs_.reset();
    if (!window_) return;

    int w = 0;
    int h = 0;
    if (!SDL_GetWindowSize(window_, &w, &h)) {
        return;
    }
    int x = 0;
    int y = 0;
    const bool positioned =
        wc_.capabilities().windowPosition &&
        SDL_GetWindowPosition(window_, &x, &y);
    const WindowSize snapped = nearestWindowSize(w, h);
    if (SDL_getenv("POPTERM_DEBUG_RESIZE")) {
        logInfo("resize snap: raw {}x{} at {},{} -> {}x{}", w, h, x, y,
                snapped.w, snapped.h);
    }
    if (snapped.w == w && snapped.h == h) return;

    // Wayland returns a display origin rather than the real position, so a
    // resize there updates only the size and never pins that origin.
    if (positioned) {
        wc_.setUserRect(Rect{x, y, snapped.w, snapped.h});
    } else {
        wc_.setContentSize(snapped.w, snapped.h);
    }

    // The mapper only applies the size while mapped and the screen clamp can
    // shrink it; the grid must follow the size the window actually settles at
    // (or the rect we just pinned while hidden).
    int finalW = snapped.w;
    int finalH = snapped.h;
    if (wc_.isVisible() &&
        !SDL_GetWindowSize(window_, &finalW, &finalH)) {
        return;
    }
    if (wc_.isVisible() &&
        (finalW != snapped.w || finalH != snapped.h)) {
        if (positioned) {
            wc_.setUserRect(Rect{x, y, finalW, finalH});
        } else {
            wc_.setContentSize(finalW, finalH);
        }
    }
    computeGrid(finalW, finalH);
    resizePanes();
    dirty_ = true;
}

// Window size in points that the current grid needs. One source of truth:
// the window is resized to this and the logical presentation is set to it, so
// the two can never drift apart and force SDL to rescale the frame.
void App::Impl::contentSize(int* outW, int* outH) const {
    if (outW) *outW = grid_.contentWidth();
    if (outH) *outH = grid_.contentHeight();
}

// The configured font size is in logical pixels; the raster scale follows the
// window's backing store so HiDPI output gets native-resolution glyphs. A
// session-local zoom override wins over [font] size until it is reset.
FontSpec App::Impl::displayFont() const {
    FontSpec spec = cfg_.font;
    if (fontZoomPx_ > 0) spec.px = fontZoomPx_;
    spec.rasterScale = pixelDensity_;
    spec.language = uiLanguageTag(uiLanguage_);
    return spec;
}

// Device pixels per window point. Measured from the window's actual backing
// store, not trusted from SDL_GetWindowPixelDensity() alone: the atlas has to
// match the pixels the renderer writes, and a ratio that is too small makes
// every glyph a tiny bitmap blown up over its cell (blocky text), while one
// that is too large only wastes memory. The ratio wobbles with integer window
// sizes on a fractional-scale compositor, so resolvePixelDensity() absorbs
// moves under 0.02 instead of rebuilding the atlas. Returns true when the
// density actually changed.
bool App::Impl::updatePixelDensity() {
    if (!window_) return false;

    float measured = SDL_GetWindowPixelDensity(window_);
    int pointsW = 0;
    int pointsH = 0;
    int pixelsW = 0;
    int pixelsH = 0;
    if (SDL_GetWindowSize(window_, &pointsW, &pointsH) &&
        SDL_GetWindowSizeInPixels(window_, &pixelsW, &pixelsH)) {
        measured = pixelsPerPoint(pointsW, pixelsW);
    }

    const PixelDensityUpdate update =
        resolvePixelDensity(pixelDensity_, measured);
    if (!update.changed) return false;
    pixelDensity_ = update.density;
    return true;
}

void App::Impl::logRasterDensity() const {
    if (!window_) return;
    int pointsW = 0;
    int pointsH = 0;
    int pixelsW = 0;
    int pixelsH = 0;
    SDL_GetWindowSize(window_, &pointsW, &pointsH);
    SDL_GetWindowSizeInPixels(window_, &pixelsW, &pixelsH);
    const float displayScale = SDL_GetWindowDisplayScale(window_);
    const float backingRatio = pixelsPerPoint(pointsW, pixelsW);
    logInfo("display: raster density {:.2f}x (display scale {:.2f}, backing "
            "ratio {:.3f}, {}x{} points, {}x{} pixels)",
            static_cast<double>(pixelDensity_),
            static_cast<double>(displayScale),
            static_cast<double>(backingRatio), pointsW, pointsH, pixelsW,
            pixelsH);
}

// Display geometry can change without the backing scale changing (same-DPI
// monitors, an output removed, usable bounds moved by a bar/dock). The
// controller must see the fresh bounds even when refreshPixelDensity() below
// finds nothing to re-rasterise.
void App::Impl::refreshDisplayState() {
    if (!window_) return;
    wc_.refreshScreenBounds();
    wc_.refreshPinnedScreenBounds();
    refreshPixelDensity();
    dirty_ = true;
}

// A window dragged between displays with different backing scales changes its
// device pixel ratio: re-rasterise the atlas at the new density and re-fit the
// grid, since rounded cell metrics can shift by a pixel.
void App::Impl::refreshPixelDensity() {
    if (!window_) return;
    if (!updatePixelDensity()) return;

    logRasterDensity();

    if (auto font = renderer_.setFont(displayFont()); !font) {
        logWarn("font reload after display change failed: {}",
                font.error().message.c_str());
    }

    int w = 0;
    int h = 0;
    if (SDL_GetWindowSize(window_, &w, &h)) {
        computeGrid(w, h);
        resizePanes();
        // Cell metrics may have changed: old selections and the menu position
        // no longer map to the same text.
        clearSelection();
        closeContextMenu();
        clearTabBarHover();
        resetClickState();
        textInput_.invalidateArea();
        int contentW = 0;
        int contentH = 0;
        contentSize(&contentW, &contentH);
        wc_.setContentSize(contentW, contentH);
        if (wc_.visibility() == Visibility::Hidden) {
            updateLogicalPresentation(contentW, contentH);
        }
    }
    dirty_ = true;
}

// One zoom step from the size in effect. applyFontZoom() owns the font reload
// and the range rejection, so this only decides whether the key does anything.
void App::Impl::zoomFont(int deltaPx) {
    if (!window_ || !sdlRenderer_) return;
    const int currentPx = displayFont().px;
    const int nextPx = nextFontZoomPx(currentPx, deltaPx);
    if (nextPx == currentPx) return;  // at a bound: the key is ignored
    applyFontZoom(nextPx);
}

// Reset drops the override instead of asking for one particular size: the
// config's [font] size (which may itself be outside the zoom range) is what
// the process started with.
void App::Impl::resetFontZoom() {
    if (fontZoomPx_ == 0) return;
    applyFontZoom(0);
}

void App::Impl::applyFontZoom(int nextZoomPx) {
    if (!window_ || !sdlRenderer_) return;

    int windowW = 0;
    int windowH = 0;
    if (!SDL_GetWindowSize(window_, &windowW, &windowH) || windowW <= 0 ||
        windowH <= 0) {
        return;
    }

    const int previousZoomPx = fontZoomPx_;
    const int previousPx = displayFont().px;
    fontZoomPx_ = nextZoomPx;
    const int nextPx = displayFont().px;
    if (nextPx == previousPx) {
        // A reset whose configured size equals the live override: the
        // override is gone but the atlas already holds the right glyphs.
        dirty_ = true;
        return;
    }

    // Both rejection paths must leave the font, every pane's grid and the
    // engine's cell metrics exactly as they were, so undo the override and
    // re-rasterise the old size before returning.
    auto restore = [&]() {
        fontZoomPx_ = previousZoomPx;
        if (auto font = renderer_.setFont(displayFont()); !font) {
            logWarn("font restore after a rejected zoom failed: {}",
                    font.error().message.c_str());
        }
        dirty_ = true;
    };

    if (auto font = renderer_.setFont(displayFont()); !font) {
        logWarn("font zoom to {}px failed: {}", nextPx,
                font.error().message.c_str());
        restore();
        return;
    }

    // The window rect is deliberately left alone: zoom changes how many cells
    // fit in it, not its size. A step that drops the current rect below the
    // app's pane minimum (at least 20x3 cells) is rejected; the zoom range
    // alone only guarantees an unusable 2x2 grid.
    const WindowSize minimum = minimumWindowSize();
    const bool fits = windowW >= minimum.w && windowH >= minimum.h;
    const int cellW = std::max(1, renderer_.cellWidth());
    const int cellH = std::max(1, renderer_.cellHeight());
    if (!fits) {
        logInfo("font zoom to {}px rejected: the window {}x{} is smaller "
                "than the {}x{} minimum",
                nextPx, windowW, windowH, minimum.w, minimum.h);
        restore();
        return;
    }

    computeGrid(windowW, windowH);
    resizePanes();
    // The minimum cell size changed with the font. The current window already
    // satisfies it, so this only updates SDL's limit and cannot resize it.
    updateWindowMinimum();
    // Cell coordinates from before the zoom no longer address the same text.
    clearSelection();
    closeContextMenu();
    clearHoverLink();
    clearTabBarHover();
    resetClickState();
    input_.clearTabBarPress();
    textInput_.invalidateArea();
    tabBarScroll_ = 0;
    tabBarMaxScroll_ = 0;
    if (!tabs_.empty()) revealTabInBar(tabs_[active_]->id);

    // A hidden window has no on-screen rect to preserve; keep its resting
    // content size in step with the zoomed grid so the next show lands on it.
    if (wc_.visibility() == Visibility::Hidden) {
        int contentW = 0;
        int contentH = 0;
        contentSize(&contentW, &contentH);
        wc_.setContentSize(contentW, contentH);
        updateLogicalPresentation(contentW, contentH);
    }
    dirty_ = true;
    logInfo("font zoom: {}px ({}x{} px cells)", nextPx, cellW, cellH);
}

// SDL renders in window points while fonts are measured in pixels. With
// HIGH_PIXEL_DENSITY on a Retina display that mismatch would draw the grid into
// a quarter of the window, so map the logical size onto the output and keep one
// coordinate space (window points) everywhere above this line.
void App::Impl::updateLogicalPresentation(int windowW, int windowH) {
    if (!sdlRenderer_ || windowW <= 0 || windowH <= 0) return;
    if (!setLogicalPresentation(sdlRenderer_, windowW, windowH)) {
        logWarn("SDL_SetRenderLogicalPresentation failed: {}", SDL_GetError());
    }
}

Result<std::pair<float, float>> App::Impl::renderPixelScale() const {
    if (!sdlRenderer_) return fail("renderer not created");
    int logicalW = 0;
    int logicalH = 0;
    if (!SDL_GetRenderLogicalPresentation(sdlRenderer_, &logicalW, &logicalH,
                                          nullptr) ||
        logicalW <= 0 || logicalH <= 0) {
        return fail("no logical presentation");
    }
    SDL_FRect dst{};
    if (!SDL_GetRenderLogicalPresentationRect(sdlRenderer_, &dst) ||
        !(dst.w > 0.0f) || !(dst.h > 0.0f)) {
        return fail("no logical presentation rect");
    }
    float renderScaleX = 1.0f;
    float renderScaleY = 1.0f;
    if (!SDL_GetRenderScale(sdlRenderer_, &renderScaleX, &renderScaleY)) {
        return fail("no render scale");
    }
    // The logical presentation rect is in output pixels and SDL applies the
    // renderer scale before it, so the physical pixel size of one logical
    // coordinate is their product. Snapping uses this actual mapping rather
    // than the nominal backing ratio: backing-store rounding can differ by a
    // fraction of a pixel and shifts the phase of every cell boundary.
    return std::pair{
        (dst.w / static_cast<float>(logicalW)) * renderScaleX,
        (dst.h / static_cast<float>(logicalH)) * renderScaleY};
}

// A settled window must render 1:1, otherwise SDL rescales the whole frame
// (non-integer scale => every glyph is resampled and the text turns soft). The
// show/hide animation resizes the window on purpose and keeps the logical size
// fixed so the content scales with it; the final settle is the first moment the
// two can be required to match again.
void App::Impl::syncLogicalPresentation() {
    if (!sdlRenderer_ || wc_.visibility() != Visibility::Visible) return;

    int w = 0;
    int h = 0;
    if (!SDL_GetWindowSize(window_, &w, &h) || w <= 0 || h <= 0) return;

    int lw = 0;
    int lh = 0;
    if (!SDL_GetRenderLogicalPresentation(sdlRenderer_, &lw, &lh, nullptr)) {
        return;
    }
    if (lw == w && lh == h) return;
    updateLogicalPresentation(w, h);
}

void App::Impl::registerHotkey() {
    IHotkey* hotkey = platform_ ? platform_->hotkey() : nullptr;
    if (!hotkey) return;
    // On a plain Wayland session without the portal backend no hotkey path
    // exists. createPlatform() already logged the actionable fallback
    // (portal/desktop shortcut/POPTERM_XWAYLAND=1); do not retry.
    if (!platform_->capabilities().hotkey) return;
    if (attemptedHotkey_ && *attemptedHotkey_ == cfg_.hotkey &&
        hotkey->isRegistered()) {
        return;
    }
    attemptedHotkey_ = cfg_.hotkey;

    hotkey->unregister();

    HotkeySpec spec;
    std::string err;
    if (!parseHotkey(cfg_.hotkey, &spec, &err)) {
        logWarn("hotkey '{}' is invalid ({}); bind `popterm --toggle` in your "
                "desktop settings instead",
                cfg_.hotkey.c_str(), err.c_str());
        return;
    }
    if (!hotkey->registerHotkey(
            spec,
            [this](std::string_view activationToken) {
                logDebug("hotkey: pressed");
                noteShowRequest();
                toggleWindow(activationToken);
            },
            &err)) {
        // A backend can still fail for a config-independent reason (the chord
        // is taken, XWayland is missing); keep the actionable line.
        logWarn("hotkey {} could not be registered ({}); bind `popterm "
                "--toggle` in your desktop settings",
                hotkeyToString(spec).c_str(), err.c_str());
    }
    // Success is logged by the backend: X11/macOS confirm synchronously, the
    // GlobalShortcuts portal confirms asynchronously in pollEvents().
}

void App::Impl::onWindowResized(int eventW, int eventH) {
    // Center/CursorScreen implement the scale-in by resizing the window, so the
    // showing/hiding frames emit resize events of their own. Only a resize that
    // arrives while the window is settled is an external size change; treating
    // the animation's intermediate sizes as content resize would restart the
    // grid (and, for Center, shrink the window on every hide).
    if (wc_.visibility() != Visibility::Visible) return;

    int w = 0;
    int h = 0;
    if (!SDL_GetWindowSize(window_, &w, &h)) {
        logWarn("SDL_GetWindowSize failed: {}", SDL_GetError());
        return;
    }
    // Drop stale events that were queued while the animation changed the size.
    if (eventW != w || eventH != h) return;

    updateLogicalPresentation(w, h);
    computeGrid(w, h);
    resizePanes();
    // Cell coordinates from before the resize no longer mean anything, and
    // tab rects (including the close crosses) have moved.
    clearSelection();
    closeContextMenu();
    clearTabBarHover();
    clearHoverLink();
    resetClickState();
    input_.clearTabBarPress();
    textInput_.invalidateArea();
    // The viewport width changed; clamp through a rebuild and keep the active
    // tab in sight instead of leaving the row scrolled into empty space.
    tabBarScroll_ = 0;
    tabBarMaxScroll_ = 0;
    if (!tabs_.empty()) revealTabInBar(tabs_[active_]->id);
    // A programmatic resize (font/padding/placement apply, or the show
    // animation settling) lands exactly on the controller's target; only a
    // platform resize that leaves it means the user dragged an edge. That
    // distinction keeps placement live for a window the user never resized.
    const Rect target = wc_.rect();
    const bool userResize = w != target.w || h != target.h;
    if (userResize) {
        int windowX = 0;
        int windowY = 0;
        if (wc_.capabilities().windowPosition &&
            SDL_GetWindowPosition(window_, &windowX, &windowY)) {
            wc_.setUserRect(Rect{windowX, windowY, w, h});
        } else {
            // Wayland's SDL_GetWindowPosition is only a display origin, not
            // the real window position; pin the size without that fake origin.
            wc_.setContentSize(w, h);
        }
        resizeSnapDeadlineMs_ = SDL_GetTicks() + kResizeSnapDelayMs;
    }
    if (SDL_getenv("POPTERM_DEBUG_RESIZE")) {
        logInfo("resize: event {}x{} window {}x{} target {},{} {}x{} user={}",
                eventW, eventH, w, h, target.x, target.y, target.w, target.h,
                userResize ? 1 : 0);
    }
    dirty_ = true;
}

int App::Impl::cellX(float windowX) const { return focusedGeometry().cellX(windowX); }

int App::Impl::cellY(float windowY) const { return focusedGeometry().cellY(windowY); }

bool App::Impl::hasSelection() const { return selectionHasContent(sel_); }

std::optional<SelRange> App::Impl::displaySelection() const {
    if (!hasSelection()) return std::nullopt;
    const TerminalSession* session = activeSession();
    if (!session || sel_.paneId != session->id()) return std::nullopt;
    const VTermEngine& term = session->engine();
    const int firstAbsolute = term.historyLines() - term.scrollOffset();
    return selectionToDisplay(sel_, firstAbsolute, term.rows(), term.cols());
}

void App::Impl::clearSelection() {
    stopSelectionAutoscroll();
    selectionPane_ = 0;
    if (!sel_.active) return;
    sel_ = Selection{};
    selectionEvictedBase_ = 0;
    selectionAltScreen_ = false;
    input_.cancelSelectionDrag();
    dirty_ = true;
}

// The pane whose text the selection addresses. A pane can be closed between
// frames; the caller treats nullptr as "drop the selection".
TerminalSession* App::Impl::selectionSession() {
    if (!sel_.active || sel_.paneId == 0) return nullptr;
    Tab* tab = activeTabModel();
    return tab ? tab->session(sel_.paneId) : nullptr;
}

void App::Impl::stopSelectionAutoscroll() {
    selectionAutoscrollNextMs_ = 0;
    selDragRegion_ = GridRegion::Inside;
}

void App::Impl::updateSelectionEndpoint(float x, float y, GridRegion region,
                                        bool allowAutoscroll) {
    TerminalSession* session = selectionSession();
    if (!session || !sel_.active) {
        stopSelectionAutoscroll();
        return;
    }
    VTermEngine& term = session->engine();
    const Tab* tab = activeTabModel();
    const PaneSlot* slot = tab ? paneSlot(*tab, sel_.paneId) : nullptr;
    if (!slot) {
        stopSelectionAutoscroll();
        return;
    }

    const GridGeometry geom = paneGeometry(*slot);
    const int firstAbsolute = term.historyLines() - term.scrollOffset();
    const int totalRows = term.historyLines() + term.rows();
    if (totalRows <= 0 || term.cols() <= 0) {
        stopSelectionAutoscroll();
        return;
    }

    selDragRegion_ = region;
    selDragCol_ = geom.cellX(x);
    int displayRow = geom.cellY(y);
    if (region == GridRegion::Above) {
        displayRow = 0;
    } else if (region == GridRegion::Below) {
        displayRow = std::max(0, geom.rows - 1);
    }
    const int absoluteRow =
        std::clamp(firstAbsolute + displayRow, 0, totalRows - 1);
    moveSelectionEnd(sel_, absoluteRow, selDragCol_, 0, totalRows - 1,
                     term.cols());
    dirty_ = true;

    if (allowAutoscroll && selectionAutoscrollActive(region,
                                                     term.modes().altScreen)) {
        if (selectionAutoscrollNextMs_ == 0) {
            selectionAutoscrollNextMs_ =
                SDL_GetTicks() + kSelectionAutoscrollMs;
        }
    } else {
        selectionAutoscrollNextMs_ = 0;
    }
}

void App::Impl::tickRailHover(uint64_t nowMs) {
    // A hidden or animating window has no rail to grow; drop in-flight
    // progress so a later show starts from the uniform resting width.
    if (wc_.visibility() != Visibility::Visible) {
        railHoverAnim_.reset();
        return;
    }
    if (railHoverAnim_.advance(nowMs, input_.railHoveredCommand())) {
        dirty_ = true;
    }
}

void App::Impl::tickSelectionAutoscroll(uint64_t nowMs) {
    if (selectionAutoscrollNextMs_ == 0 ||
        nowMs < selectionAutoscrollNextMs_) {
        return;
    }
    selectionAutoscrollNextMs_ = nowMs + kSelectionAutoscrollMs;

    TerminalSession* session = selectionSession();
    if (!session || !sel_.active ||
        selDragRegion_ == GridRegion::Inside) {
        stopSelectionAutoscroll();
        return;
    }
    VTermEngine& term = session->engine();
    if (term.modes().altScreen) {
        // The alternate screen has no scrollback view.
        stopSelectionAutoscroll();
        return;
    }

    const int step = selectionScrollStep(selDragRegion_);
    const int before = term.scrollOffset();
    if (step > 0) {
        term.scrollUp(step);
    } else if (step < 0) {
        term.scrollDown(-step);
    }
    if (term.scrollOffset() != before) {
        clearHoverLink();
        dirty_ = true;
    }

    // Pin the moving end to the near edge of the *current* viewport. This is
    // what makes the selection grow (up) or shrink (down) while the text
    // scrolls, instead of dragging a fixed absolute row along.
    const int firstAbsolute = term.historyLines() - term.scrollOffset();
    const int totalRows = term.historyLines() + term.rows();
    if (totalRows <= 0 || term.cols() <= 0) {
        stopSelectionAutoscroll();
        return;
    }
    const int displayRow =
        selDragRegion_ == GridRegion::Above ? 0 : term.rows() - 1;
    const int absoluteRow =
        std::clamp(firstAbsolute + displayRow, 0, totalRows - 1);
    const SelectionPoint previousEnd = sel_.end;
    if (moveSelectionEnd(sel_, absoluteRow, selDragCol_, 0, totalRows - 1,
                         term.cols()) &&
        (sel_.end.row != previousEnd.row ||
         sel_.end.col != previousEnd.col)) {
        dirty_ = true;
    }
}

void App::Impl::syncSelectionWithEngine() {
    if (!sel_.active) return;
    TerminalSession* session = selectionSession();
    if (!session) {
        clearSelection();
        return;
    }
    VTermEngine& term = session->engine();
    const bool altScreen = term.modes().altScreen;
    if (altScreen != selectionAltScreen_) {
        // The alternate screen is a different buffer; coordinates from the
        // other screen (or its scrollback) no longer describe the text.
        clearSelection();
        return;
    }

    const uint64_t evicted = term.evictedLines();
    if (evicted < selectionEvictedBase_) {
        // The engine restarted and absolute rows restarted with it.
        clearSelection();
        return;
    }
    if (evicted > selectionEvictedBase_) {
        const uint64_t delta = evicted - selectionEvictedBase_;
        selectionEvictedBase_ = evicted;
        // More evictions than int rows can describe means the selection is
        // long gone; clamp the count instead of overflowing.
        const int evictedRows =
            delta > static_cast<uint64_t>(std::numeric_limits<int>::max())
                ? std::numeric_limits<int>::max()
                : static_cast<int>(delta);
        if (evictSelection(sel_, evictedRows) ==
            SelectionEviction::Cleared) {
            clearSelection();
            return;
        }
        dirty_ = true;
    }

    const int totalRows = term.historyLines() + term.rows();
    const SelectionEviction clamped =
        clampSelection(sel_, 0, totalRows - 1, term.cols());
    if (clamped == SelectionEviction::Cleared) {
        clearSelection();
    } else if (clamped != SelectionEviction::Unchanged) {
        dirty_ = true;
    }
}

// The URL under a window point in one pane, or nullopt when that point is not
// on that pane's grid: chrome, another pane, padding, an open context menu, or
// anywhere while the window animates (raw points then do not map onto the
// logical-space grid).
std::optional<UrlSpan> App::Impl::linkAtPoint(int paneId, float x, float y,
                                              int* row) const {
    if (row) *row = -1;
    const Tab* tab = activeTabModel();
    if (!tab) return std::nullopt;
    const TerminalSession* session = tab->session(paneId);
    const PaneSlot* slot = paneSlot(*tab, paneId);
    if (!session || !slot) return std::nullopt;
    if (!wc_.isVisible() || wc_.isAnimating()) return std::nullopt;
    if (input_.menuOpen()) return std::nullopt;
    const GridGeometry geom = paneGeometry(*slot);
    const bool paneFocused = paneId == tab->focused;
    // Chrome only exists on the focused pane.
    if (paneFocused && searchOpen_ &&
        geom.searchBarRect(kSearchBarCells)
            .contains(static_cast<int>(x), static_cast<int>(y))) {
        return std::nullopt;
    }
    // The scrollbar overlays the right edge of the grid; it is chrome, so a
    // URL underneath must neither light up nor open.
    if (paneFocused && !session->engine().modes().altScreen &&
        session->engine().historyLines() > 0) {
        const Rect scrollbar = geom.scrollbarRect();
        if (scrollbar.w > 0 &&
            scrollbar.contains(static_cast<int>(x), static_cast<int>(y))) {
            return std::nullopt;
        }
    }
    // The marker rail is its own column left of the scrollbar: while it is
    // visible, its hot zone consumes the press before any link underneath,
    // so the underline must not light up there either. The cheap geometry
    // guard keeps the O(marks) visibility build off the common path.
    if (paneFocused && cfg_.railShow &&
        !session->engine().modes().altScreen &&
        session->engine().historyLines() > session->engine().rows()) {
        const Rect track = geom.railRect(kRailWidthPx);
        if (track.w > 0) {
            const Rect hot = railHotZone(track);
            if (hot.contains(static_cast<int>(x), static_cast<int>(y))) {
                const std::vector<RailCommand> commands =
                    pairRailCommands(session->engine().commandMarks());
                if (railVisible(session->engine().modes().altScreen,
                                session->engine().historyLines(),
                                session->engine().rows(),
                                static_cast<int>(commands.size()), geom.cols,
                                cfg_.railShow)) {
                    return std::nullopt;
                }
            }
        }
    }

    // Only the cells themselves count, not the padding or the empty area
    // below/right of a grid that does not fill the window.
    const int left = geom.gridLeft();
    const int top = geom.gridTop();
    const int right = left + geom.cols * geom.cellW;
    const int bottom = top + geom.rows * geom.cellH;
    if (x < static_cast<float>(left) || x >= static_cast<float>(right) ||
        y < static_cast<float>(top) || y >= static_cast<float>(bottom)) {
        return std::nullopt;
    }

    const int col = geom.cellX(x);
    const int displayRow = geom.cellY(y);
    // OSC 8 wins over visible-text detection: a program that emitted a link
    // means that cell, even if the displayed spelling also looks like a URL.
    // A URI the opener would reject stays ordinary text, so it must not get a
    // hover underline or pointer cursor either.
    if (const std::optional<HyperlinkSpan> hyperlink =
            session->engine().hyperlinkAt(col, displayRow);
        hyperlink && isOpenableHyperlinkUri(hyperlink->uri)) {
        if (row) *row = displayRow;
        return UrlSpan{hyperlink->startCol, hyperlink->endCol, hyperlink->uri};
    }
    const std::optional<UrlSpan> url =
        urlAt(session->engine().row(displayRow), col);
    if (url && row) *row = displayRow;
    return url;
}

void App::Impl::updateHoverLink(float x, float y) {
    const int paneId = paneUnderPointer(x, y);
    if (paneId == 0) {
        clearHoverLink();
        return;
    }
    int row = -1;
    std::optional<UrlSpan> next = linkAtPoint(paneId, x, y, &row);
    // Only a change in the span (or its row/pane) needs a repaint: moving
    // inside one URL must not mark every motion event dirty.
    if (next == hoverLink_ && row == hoverLinkRow_ &&
        paneId == hoverLinkPane_) {
        syncHoverCursor();
        return;
    }
    const bool hasLink = next.has_value();
    hoverLink_ = std::move(next);
    hoverLinkRow_ = row;
    hoverLinkPane_ = hasLink ? paneId : 0;
    dirty_ = true;
    syncHoverCursor();
}

void App::Impl::clearHoverLink() {
    const bool hadLink = hoverLink_.has_value() || hoverLinkRow_ >= 0 ||
                         hoverLinkPane_ != 0;
    hoverLink_.reset();
    hoverLinkRow_ = -1;
    hoverLinkPane_ = 0;
    if (hadLink) dirty_ = true;
    syncHoverCursor();
}

// Pointer feedback: link hover shows a pointing hand; a divider shows the
// matching resize arrows. Cursors are created once and reused.
void App::Impl::syncHoverCursor() {
    if (!window_) return;
    HoverCursor want = HoverCursor::Default;
    if (dividerDragActive_ || hoveredDividerSplitId_ != 0) {
        want = hoveredDividerAxis_ == SplitAxis::Columns
                   ? HoverCursor::ResizeEW
                   : HoverCursor::ResizeNS;
    } else if (hoverLink_) {
        want = HoverCursor::Pointer;
    }
    if (want == hoverCursor_) return;

    SDL_Cursor* cursor = nullptr;
    switch (want) {
        case HoverCursor::Pointer:
            if (!pointerCursor_) {
                pointerCursor_ =
                    SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
            }
            cursor = pointerCursor_;
            break;
        case HoverCursor::ResizeEW:
            if (!ewCursor_) {
                ewCursor_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_EW_RESIZE);
            }
            cursor = ewCursor_;
            break;
        case HoverCursor::ResizeNS:
            if (!nsCursor_) {
                nsCursor_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_NS_RESIZE);
            }
            cursor = nsCursor_;
            break;
        case HoverCursor::Default:
            // SDL owns the default cursor; it must not be destroyed.
            cursor = SDL_GetDefaultCursor();
            break;
    }
    if (!cursor) return;  // leave whatever SDL is showing
    SDL_SetCursor(cursor);
    hoverCursor_ = want;
}

int App::Impl::paneUnderPointer(float x, float y) const {
    const Tab* tab = activeTabModel();
    if (!tab) return 0;
    return paneAt(tab->layout, static_cast<int>(x), static_cast<int>(y));
}

const PaneDivider* App::Impl::dividerUnderPointer(float x, float y) const {
    const Tab* tab = activeTabModel();
    if (!tab) return nullptr;
    // Chrome wins inside its own rect: a scrollbar or rail drawn against a
    // pane edge stays draggable even if a future layout lets it touch the
    // divider band.
    if (const PaneSlot* slot = focusedSlot()) {
        const GridGeometry geom = paneGeometry(*slot);
        const Rect bar = geom.scrollbarRect();
        if (bar.w > 0 &&
            bar.contains(static_cast<int>(x), static_cast<int>(y))) {
            return nullptr;
        }
    }
    return dividerAt(tab->layout, static_cast<int>(x), static_cast<int>(y));
}

void App::Impl::beginDividerDrag(const PaneDivider& divider, int tabIndex) {
    logDebug("pane divider drag begin (split {}, tab {})", divider.splitId,
             tabIndex);
    dividerDragActive_ = true;
    dividerDragSplitId_ = divider.splitId;
    dividerDragTab_ = tabIndex;
    hoveredDividerSplitId_ = divider.splitId;
    hoveredDividerAxis_ = divider.axis;
    clearHoverLink();
    syncHoverCursor();
    dirty_ = true;
}

void App::Impl::updateDividerDrag(float x, float y) {
    if (!dividerDragActive_ || dividerDragTab_ < 0) return;
    const size_t index = static_cast<size_t>(dividerDragTab_);
    if (index >= tabs_.size()) {
        cancelDividerDrag();
        return;
    }
    Tab& tab = *tabs_[index];
    int w = 0;
    int h = 0;
    if (!window_ || !SDL_GetWindowSize(window_, &w, &h)) {
        w = grid_.contentWidth();
        h = grid_.contentHeight();
    }
    const PaneLayoutContext ctx = paneLayoutContext(w, h);
    const int pointer = hoveredDividerAxis_ == SplitAxis::Columns
                            ? static_cast<int>(std::lround(x))
                            : static_cast<int>(std::lround(y));
    if (!tab.tree.dragDivider(dividerDragSplitId_, pointer, ctx)) return;
    relayoutPanes(w, h);
    resizePanes();
    dirty_ = true;
}

void App::Impl::endDividerDrag() {
    logDebug("pane divider drag end (split {})", dividerDragSplitId_);
    dividerDragActive_ = false;
    dividerDragSplitId_ = 0;
    dividerDragTab_ = -1;
    dirty_ = true;
    syncHoverCursor();
}

void App::Impl::cancelDividerDrag() {
    if (!dividerDragActive_ && hoveredDividerSplitId_ == 0) return;
    logDebug("pane divider drag cancelled (split {})", dividerDragSplitId_);
    dividerDragActive_ = false;
    dividerDragSplitId_ = 0;
    dividerDragTab_ = -1;
    hoveredDividerSplitId_ = 0;
    dirty_ = true;
    syncHoverCursor();
}

void App::Impl::resetCursorBlink() {
    cursorOn_ = true;
    blinkNextMs_ = SDL_GetTicks() + 500;
}

void App::Impl::setScrollOffset(int offset) {
    const int before = engine().scrollOffset();
    engine().setScrollOffset(offset);
    const int moved = engine().scrollOffset() - before;
    if (moved == 0) return;
    logDebug("scroll: {} -> {} ({} history row(s))", before,
             engine().scrollOffset(), engine().historyLines());
    // The viewport moved: the link hover was anchored to a display row, not
    // to the text that just scrolled under the pointer.
    clearHoverLink();
    // The selection is stored in absolute rows, so it stays on its text
    // without any viewport translation here.
    dirty_ = true;
}

void App::Impl::scrollByLines(int lines) {
    if (lines == 0) return;
    setScrollOffset(engine().scrollOffset() + lines);
}

// Search opens with an empty query by design: restoring the previous query
// would make Escape/undo semantics ambiguous, and a stale reveal target can
// point at a line that scrolled away. Matches are recomputed on every edit.
void App::Impl::openSearch() {
    if (tabs_.empty()) return;
    closeContextMenu();
    clearSelection();
    // The search field owns text now; a chord's pending composed character
    // must not be mistaken for the first query keystroke.
    pendingTextKeys_.clear();
    releaseCapacity(pendingTextKeys_);
    searchOpen_ = true;
    // Cancel any terminal composition and restart text input for the search
    // context; the area cache is invalidated so the search bar rect is sent.
    resetTextInputContext();
    logDebug("search: opened");
    searchQuery_.clear();
    releaseCapacity(searchQuery_);
    searchMatches_.clear();
    releaseCapacity(searchMatches_);
    searchMaxSpanRows_ = 1;
    searchCurrent_ = -1;
    searchDirty_ = false;
    searchRefreshEarliestMs_ = 0;
    resetCursorBlink();
    dirty_ = true;
}

void App::Impl::closeSearch(bool resetInput) {
    if (!searchOpen_) return;
    searchOpen_ = false;
    logDebug("search: closed");
    pendingTextKeys_.clear();
    releaseCapacity(pendingTextKeys_);
    searchQuery_.clear();
    releaseCapacity(searchQuery_);
    searchMatches_.clear();
    releaseCapacity(searchMatches_);
    searchMaxSpanRows_ = 1;
    searchCurrent_ = -1;
    searchDirty_ = false;
    searchRefreshEarliestMs_ = 0;
    searchClickConsumed_ = false;
    if (resetInput) {
        // The terminal owns text input again: cancel the search composition
        // and re-enable input for the cursor rect.
        resetTextInputContext();
    }
    // Keys go back to the terminal: handleKeyDown stops passing searchOpen_.
    dirty_ = true;
}

void App::Impl::refreshSearch() { refreshSearchMatches(false); }

void App::Impl::refreshSearchMatches(bool preserveCurrent) {
    if (!searchOpen_) return;
    searchDirty_ = false;
    searchRefreshEarliestMs_ = SDL_GetTicks() + kSearchRefreshThrottleMs;

    TerminalSession* tab = activeSession();
    if (!tab) {
        searchMatches_.clear();
        searchMaxSpanRows_ = 1;
        searchCurrent_ = -1;
        dirty_ = true;
        return;
    }
    VTermEngine& term = tab->engine();

    // Remember the row/column, not the index: newly appended output can add
    // matches before the current one, and a trimmed scrollback shifts rows.
    int previousRow = -1;
    int previousCol = -1;
    if (preserveCurrent && searchCurrent_ >= 0 &&
        searchCurrent_ < static_cast<int>(searchMatches_.size())) {
        const SearchMatch& previous =
            searchMatches_[static_cast<std::size_t>(searchCurrent_)];
        previousRow = previous.row;
        previousCol = previous.startCol;
    }

    searchMatches_ = term.search(searchQuery_);
    searchMaxSpanRows_ = searchMatchSpanRows(searchMatches_);
    if (searchMatches_.empty()) {
        searchCurrent_ = -1;
        dirty_ = true;
        return;
    }
    if (previousRow >= 0) {
        // Output-driven refresh: keep the nearest match highlighted and do
        // not reveal it. The user's viewport must not jump on every line the
        // shell prints.
        searchCurrent_ =
            nearestSearchMatch(searchMatches_, previousRow, previousCol);
        dirty_ = true;
        return;
    }
    if (preserveCurrent) {
        // The query had no current match before (e.g. it just started
        // matching); select the topmost hit but still do not reveal.
        searchCurrent_ = 0;
        dirty_ = true;
        return;
    }
    // A new query selects its first match and brings it into view.
    searchCurrent_ = 0;
    term.revealRow(searchMatches_.front().row);
    clearHoverLink();
    resetCursorBlink();
    dirty_ = true;
}

void App::Impl::refreshSearchForOutput() {
    if (!searchOpen_ || !searchDirty_) return;
    if (searchQuery_.empty()) {
        // An empty query has no matches to keep in sync.
        searchDirty_ = false;
        return;
    }
    if (SDL_GetTicks() < searchRefreshEarliestMs_) return;
    refreshSearchMatches(true);
}

void App::Impl::searchStep(int delta) {
    if (!searchOpen_ || searchMatches_.empty() || delta == 0) return;
    const int total = static_cast<int>(searchMatches_.size());
    searchCurrent_ = ((searchCurrent_ + delta) % total + total) % total;
    logDebug("search: match {}/{}", searchCurrent_ + 1, total);
    if (TerminalSession* tab = activeSession()) {
        VTermEngine& term = tab->engine();
        const int matchRow =
            searchMatches_[static_cast<size_t>(searchCurrent_)].row;
        // Only scroll when the match's first row is off screen; stepping
        // through matches already in view must not re-centre the viewport.
        const int displayRow =
            matchRow - (term.historyLines() - term.scrollOffset());
        if (displayRow < 0 || displayRow >= term.rows()) {
            term.revealRow(matchRow);
            // revealRow may scroll the viewport.
            clearHoverLink();
        }
    }
    resetCursorBlink();
    dirty_ = true;
}

void App::Impl::searchBackspace() {
    if (!searchOpen_ || searchQuery_.empty()) return;
    // Erase one UTF-8 codepoint, not one byte: step back over continuation
    // bytes first.
    size_t pos = searchQuery_.size() - 1;
    while (pos > 0 &&
           (static_cast<unsigned char>(searchQuery_[pos]) & 0xC0) == 0x80) {
        --pos;
    }
    searchQuery_.erase(pos);
    refreshSearch();
}

void App::Impl::searchAppend(std::string_view text) {
    if (!searchOpen_ || text.empty()) return;
    bool changed = false;
    for (const char ch : text) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        // C0 controls and DEL never belong in the query; UTF-8 continuation
        // bytes are >= 0x80 and pass through unchanged.
        if (byte < 0x20 || byte == 0x7f) continue;
        searchQuery_.push_back(ch);
        changed = true;
    }
    if (changed) {
        logDebug("search: query is {} byte(s)", searchQuery_.size());
        refreshSearch();
    }
}

// Absolute match rows -> display rows for the current viewport. A match that
// crosses a soft wrap contributes one highlight per visible row; the helper
// also clips a match whose start row is above the viewport and sorts by row,
// which GridPainter relies on.
void App::Impl::buildSearchHighlights(
    std::vector<SearchHighlight>& out) const {
    out.clear();
    if (!searchOpen_ || searchMatches_.empty()) return;
    const TerminalSession* tab = activeSession();
    if (!tab) return;

    const VTermEngine& term = tab->engine();
    const int firstAbsolute = term.historyLines() - term.scrollOffset();
    visibleSearchHighlightsInto(searchMatches_, firstAbsolute, term.rows(),
                                term.cols(), searchCurrent_,
                                searchMaxSpanRows_, out);
}

void App::Impl::selectAt(int x, int y, int clicks) {
    TerminalSession* session = activeSession();
    if (!session) return;
    VTermEngine& term = session->engine();
    const int totalRows = term.historyLines() + term.rows();
    if (totalRows <= 0 || term.cols() <= 0) return;

    const int firstAbsolute = term.historyLines() - term.scrollOffset();
    const int absoluteRow =
        std::clamp(firstAbsolute + y, 0, totalRows - 1);
    const int col = std::clamp(x, 0, term.cols() - 1);
    sel_.active = true;
    sel_.paneId = session->id();
    sel_.anchor = SelectionPoint{absoluteRow, col};
    sel_.end = sel_.anchor;
    sel_.clicks = clicks;
    selectionEvictedBase_ = term.evictedLines();
    selectionAltScreen_ = term.modes().altScreen;

    if (clicks == 2) {
        // Word selection stays inside one displayed row, wrapped or not. Use
        // the row span instead of repeated cell() lookups: history rows decode
        // from the left, so a per-column loop would be quadratic.
        const int lastCol = term.cols() - 1;
        const std::span<const Cell> row = term.row(y);
        const auto codepointAt = [&](int column) -> uint32_t {
            return column >= 0 && column < static_cast<int>(row.size())
                       ? row[static_cast<size_t>(column)].cp
                       : 0;
        };
        if (isWordCodepoint(codepointAt(x))) {
            int sx = x;
            int ex = x;
            while (sx > 0 && isWordCodepoint(codepointAt(sx - 1))) --sx;
            while (ex < lastCol && isWordCodepoint(codepointAt(ex + 1))) {
                ++ex;
            }
            sel_.anchor.col = sx;
            sel_.end.col = ex;
        }
    } else if (clicks >= 3) {
        // A triple click takes the whole logical line: the soft-wrap
        // continuations above and below belong to it, hard breaks do not.
        const auto [first, last] = term.logicalLineBounds(absoluteRow);
        sel_.anchor = SelectionPoint{first, 0};
        sel_.end = SelectionPoint{last, term.cols() - 1};
    }
    dirty_ = true;
}

void App::Impl::extendSelection(uint32_t key) {
    TerminalSession* session = activeSession();
    if (!session) return;
    VTermEngine& term = session->engine();
    const int totalRows = term.historyLines() + term.rows();
    const int cols = term.cols();
    if (totalRows <= 0 || cols <= 0) return;

    if (!sel_.active || sel_.paneId != session->id()) {
        // No selection yet: the fixed end is the terminal cursor. It lives on
        // the live grid, so its absolute row is historyLines() + cursor.y.
        const CursorState cursor = term.cursor();
        const int cursorRow =
            term.historyLines() +
            std::clamp(cursor.y, 0, std::max(0, term.rows() - 1));
        const int cursorCol = std::clamp(cursor.x, 0, cols - 1);
        sel_.active = true;
        sel_.paneId = session->id();
        sel_.anchor = SelectionPoint{
            std::clamp(cursorRow, 0, totalRows - 1), cursorCol};
        sel_.end = sel_.anchor;
        sel_.clicks = 1;
        selectionEvictedBase_ = term.evictedLines();
        selectionAltScreen_ = term.modes().altScreen;
    }

    int row = std::clamp(sel_.end.row, 0, totalRows - 1);
    int col = std::clamp(sel_.end.col, 0, cols - 1);
    // The alternate screen has no scrollback view, so its selection must stay
    // inside the live grid even when the primary screen keeps history rows
    // below the same absolute coordinate space.
    const int firstSelectableRow =
        term.modes().altScreen ? term.historyLines() : 0;
    row = std::clamp(row, firstSelectableRow, totalRows - 1);
    switch (key) {
        case SDLK_LEFT:
            if (col > 0) {
                --col;
            } else if (row > firstSelectableRow) {
                --row;
                col = cols - 1;
            }
            break;
        case SDLK_RIGHT:
            if (col < cols - 1) {
                ++col;
            } else if (row + 1 < totalRows) {
                ++row;
                col = 0;
            }
            break;
        case SDLK_UP:
            if (row > firstSelectableRow) --row;
            break;
        case SDLK_DOWN:
            if (row + 1 < totalRows) ++row;
            break;
        case SDLK_HOME:
            col = 0;
            break;
        case SDLK_END:
            col = cols - 1;
            break;
        default:
            return;
    }
    sel_.end = SelectionPoint{row, col};
    dirty_ = true;
}

std::string App::Impl::selectionText() {
    if (!hasSelection()) return {};
    TerminalSession* session = selectionSession();
    if (!session) return {};
    const SelectionRange range = normalizedSelection(sel_);
    return session->engine().toUtf8Absolute(
        range.startCol, range.startRow, range.endCol, range.endRow);
}

void App::Impl::copySelection() {
    const std::string text = selectionText();
    if (text.empty()) return;
    logDebug("clipboard: copied {} byte(s)", text.size());
    clipboard_.write(VTermEngine::ClipboardTarget::Clipboard, text);
    dirty_ = true;
}

void App::Impl::copySelectionOnSelect() {
    if (!cfg_.copyOnSelect) return;
    const std::string text = selectionText();
    if (text.empty()) return;
    logDebug("clipboard: copied {} byte(s) on select", text.size());
    clipboard_.write(VTermEngine::ClipboardTarget::Clipboard, text);
    // X11/Wayland also publish the selection as the primary, so middle-click
    // paste works immediately. Without a real primary (macOS or a compositor
    // lacking zwp_primary_selection_device_manager_v1) the clipboard write
    // above is already the complete fallback.
    if (clipboard_.primaryAvailable()) {
        clipboard_.write(VTermEngine::ClipboardTarget::Primary, text);
    }
    dirty_ = true;
}

void App::Impl::pasteClipboard() {
    pasteFrom(VTermEngine::ClipboardTarget::Clipboard);
}

void App::Impl::pasteFrom(VTermEngine::ClipboardTarget target) {
    const std::string text = clipboard_.read(target);
    if (text.empty()) return;
    logDebug("clipboard: pasting {} byte(s)", text.size());
    engine().scrollToBottom();
    engine().sendPaste(text);
    clearSelection();
    clearHoverLink();
    resetCursorBlink();
    dirty_ = true;
}

void App::Impl::clearScreen() {
    TerminalSession* target = activeSession();
    if (!target) return;
    // Drop the local scrollback first: the shell's Ctrl+L redraw then paints
    // the live screen, and the next frame shows it.
    target->engine().clearScrollback();
    noteMemoryActivity();
    clearSelection();
    // The rail's hovered mark may have been anchored in the history that just
    // went away.
    input_.clearRailHover();
    // A host action, not a user key: send the legacy Ctrl+L even when the
    // program enabled kitty/modifyOtherKeys.
    target->engine().sendControlByte(0x0C);
    dirty_ = true;
}

void App::Impl::drainNotifications(uint64_t nowMs) {
    // Drain every pane even when the feature is off or the user is looking:
    // the queue is bounded, but stale entries must not survive a config
    // reload and fire later. Only the notification that wins the limiter
    // reaches the platform.
    int dropped = 0;
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        for (auto& [paneId, session] : tab->sessions) {
            for (VTermEngine::Notification& note :
                 session->engine().drainNotifications()) {
                // A focused app (either window) already has the user's
                // attention, and the switch being off means "no alerts at
                // all", not "fall back to a flash".
                if (!shouldAlertForNotification(cfg_.notifications,
                                                appFocused())) {
                    continue;
                }
                if (nowMs < nextNotificationMs_) {
                    ++dropped;
                    continue;
                }
                nextNotificationMs_ = nowMs + kNotificationIntervalMs;
                const bool shown =
                    platform_ && platform_->capabilities().notifications &&
                    platform_->notify(note.title, note.body);
                // Without a backend, permission or a reachable daemon the
                // alert degrades to the same in-app attention border as the
                // visual bell (plus a best-effort platform flash).
                if (!shown) {
                    logDebug("notify: fallback to in-app attention");
                    triggerAttention(nowMs);
                }
            }
        }
    }
    if (dropped > 0) {
        logDebug("notify: dropped {} notification(s) under the {} ms limit",
                 dropped, kNotificationIntervalMs);
    }
}

void App::Impl::handleBell(uint64_t nowMs) {
    const bool audibleBell =
        platform_ && platform_->capabilities().audibleBell;
    const BellAction action =
        bellAction(cfg_.bell, appFocused(), audibleBell);
    switch (action) {
        case BellAction::None:
            return;
        case BellAction::Beep:
            if (platform_ && platform_->beep()) return;
            warnAudibleBellUnavailable();
            triggerAttention(nowMs);
            return;
        case BellAction::VisualAlert:
            // An audible bell that has no working path is an explicit
            // fallback, not a focus-gated visual bell.
            if (cfg_.bell == BellMode::Audible) warnAudibleBellUnavailable();
            triggerAttention(nowMs);
            return;
    }
}

void App::Impl::triggerAttention(uint64_t nowMs) {
    attentionStartMs_ = nowMs;
    attentionActive_ = true;
    dirty_ = true;
    // Best-effort supplement for environments that honor a taskbar/title-bar
    // flash. Wayland may ignore it; the painted border is the guaranteed
    // in-app indicator.
    if (window_) SDL_FlashWindow(window_, SDL_FLASH_BRIEFLY);
}

void App::Impl::tickAttention(uint64_t nowMs) {
    if (!attentionActive_) return;
    dirty_ = true;
    if (nowMs < attentionStartMs_) return;
    if (attentionPulse(nowMs - attentionStartMs_) <= 0.0f) {
        attentionActive_ = false;
    }
}

float App::Impl::attentionStrength(uint64_t nowMs) const {
    if (!attentionActive_ || nowMs < attentionStartMs_) return 0.0f;
    return attentionPulse(nowMs - attentionStartMs_);
}

void App::Impl::warnAudibleBellUnavailable() {
    if (audibleFallbackWarned_) return;
    audibleFallbackWarned_ = true;
    logWarn("{}", audibleBellFallbackMessage());
}

void App::Impl::warnIfAudibleUnavailable() {
    if (cfg_.bell != BellMode::Audible) return;
    if (platform_ && platform_->capabilities().audibleBell) return;
    warnAudibleBellUnavailable();
}

void App::Impl::syncTitle() {
    if (!window_) return;

    // Background tabs can rename themselves too: their labels must follow.
    bool labelsChanged = false;
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        for (auto& [paneId, session] : tab->sessions) {
            if (session->engine().title() != session->title()) {
                session->setTitle(session->engine().title());
                labelsChanged = true;
            }
        }
    }
    if (labelsChanged) dirty_ = true;

    const TerminalSession* tab = activeSession();
    const std::string title =
        tab ? (tab->title().empty()
                   ? std::string(tr(uiLanguage_, "Shell ", "终端 ")) +
                         std::to_string(tab->number())
                   : tab->title())
            : "popterm";
    if (title == windowTitle_) return;
    windowTitle_ = title;
    SDL_SetWindowTitle(window_, windowTitle_.c_str());
}

void App::Impl::handleKeyDown(const SDL_Event& event) {
    KeyInput in;
    in.key = static_cast<uint32_t>(event.key.key);
    in.mods = static_cast<uint16_t>(event.key.mod);
    in.repeat = event.key.repeat != 0;
    in.escape = event.key.key == SDLK_ESCAPE;

    // Remember a press the search field owns. The matching release arrives
    // after Escape/click may have closed the field; without this it would be
    // forwarded to the shell as a lone key-up. The chord that opens search is
    // included, and auto-repeat must not duplicate the entry.
    const bool searchOwnsPress =
        searchOpen_ || hotkeyMatches(bindings_.search, in.key, in.mods);
    if (searchOwnsPress && in.key != 0) {
        const SDL_Keycode key = event.key.key;
        if (std::find(searchConsumedKeys_.begin(), searchConsumedKeys_.end(),
                      key) == searchConsumedKeys_.end()) {
            searchConsumedKeys_.push_back(key);
        }
    }

    // Keyboard actions target the focused pane; a pointer target from the
    // previous event must not leak into a scroll binding.
    actionTarget_ = nullptr;
    const InputActions actions =
        input_.keyDown(in, bindings_, tabs_.size(), searchOpen_);
    // A binding consumes the key-down, but macOS still emits the composed
    // character for Option chords (Alt+Shift+= -> ±). Remember the keycode so
    // the matching TEXT_INPUT can be swallowed.
    bool consumedBinding = false;
    for (const InputAction& action : actions) {
        if (action.type == InputActionType::Consume && action.key != 0) {
            consumedBinding = true;
            const SDL_Keycode key = static_cast<SDL_Keycode>(action.key);
            if (std::find(pendingTextKeys_.begin(), pendingTextKeys_.end(),
                          key) == pendingTextKeys_.end()) {
                pendingTextKeys_.push_back(key);
            }
        }
    }
    if (consumedBinding) {
        logDebug("keys: binding consumed key=0x{:x} mods=0x{:x}", in.key,
                 in.mods);
    }
    if (!consumedBinding) {
        // An unbound press (or a search/menu consume) proves any pending
        // chord produced no text; do not let a stale entry eat real input.
        pendingTextKeys_.clear();
    }
    runActions(actions);
}

void App::Impl::handleMouseMotion(const SDL_Event& event) {
    // A tab-bar drag owns the pointer until the release: move the window by
    // the global mouse delta and keep the router out of it.
    if (draggingWindow_) {
        tickWindowMove();
        return;
    }

    const float x = event.motion.x;
    const float y = event.motion.y;
    const uint16_t mods = static_cast<uint16_t>(SDL_GetModState());
    TabBarOverlay bar;
    buildTabBar(frameWidth(), bar);
    Tab* tab = activeTabModel();

    if (dividerDragActive_) {
        // The release can be lost when the pointer leaves the window; the
        // global button state ends the drag instead of leaving it stuck.
        const SDL_MouseButtonFlags buttons =
            SDL_GetGlobalMouseState(nullptr, nullptr);
        if ((buttons & SDL_BUTTON_LMASK) == 0) {
            endDividerDrag();
            return;
        }
        updateDividerDrag(x, y);
        return;
    }

    // A divider under the pointer is chrome: motion is consumed and the
    // cursor changes before any terminal forwarding. The context menu owns
    // the pointer while it is open, so it gets the motion instead.
    if (!input_.menuOpen()) {
        if (const PaneDivider* divider = dividerUnderPointer(x, y)) {
            const bool changed = hoveredDividerSplitId_ != divider->splitId;
            hoveredDividerSplitId_ = divider->splitId;
            hoveredDividerAxis_ = divider->axis;
            if (changed) dirty_ = true;
            clearHoverLink();
            syncHoverCursor();
            return;
        }
        if (hoveredDividerSplitId_ != 0) {
            hoveredDividerSplitId_ = 0;
            dirty_ = true;
            syncHoverCursor();
        }
    }

    // A selection or scrollbar drag owns its pane even when the pointer
    // crosses into a neighbour; otherwise the pointer's pane is the target.
    int targetPane = 0;
    if (input_.selectionDragging() && selectionPane_ != 0) {
        targetPane = selectionPane_;
    } else if (input_.scrollbarDragging() && tab) {
        targetPane = tab->focused;
    } else {
        targetPane = paneUnderPointer(x, y);
    }

    if (targetPane == 0) {
        clearHoverLink();
        PointerMove in;
        in.x = x;
        in.y = y;
        in.mods = mods;
        MarkerRailOverlay railScratch;
        actionTarget_ = nullptr;
        runActions(input_.pointerMove(
            in, pointerScene(bar, 0, nullptr, nullptr, railScratch)));
        return;
    }

    if (!input_.selectionDragging() && !input_.scrollbarDragging()) {
        updateHoverLink(x, y);
    } else {
        clearHoverLink();
    }

    const PaneSlot* slot = tab ? paneSlot(*tab, targetPane) : nullptr;
    TerminalSession* session = tab ? tab->session(targetPane) : nullptr;
    PointerMove in;
    in.x = x;
    in.y = y;
    if (slot) {
        const GridGeometry geom = paneGeometry(*slot);
        in.cellX = geom.cellX(x);
        in.cellY = geom.cellY(y);
    }
    in.mods = mods;
    MarkerRailOverlay railScratch;
    actionTarget_ = session;
    runActions(input_.pointerMove(
        in, pointerScene(bar, targetPane, slot, session, railScratch)));
}

void App::Impl::handleMouseButton(const SDL_Event& event) {
    // The release that ends a tab-bar drag belongs to the window move; the
    // router already dropped the press action. Any other button event during
    // the drag is ignored rather than starting a second interaction.
    if (draggingWindow_) {
        if (event.button.button == SDL_BUTTON_LEFT && !event.button.down) {
            draggingWindow_ = false;
            input_.clearTabBarPress();
            dirty_ = true;
            return;
        }
        if (!event.button.down) return;
        // A new press means the release that should have ended the drag never
        // arrived (window moved under the pointer, grab dropped). Recover and
        // process this press normally.
        draggingWindow_ = false;
        input_.clearTabBarPress();
    }

    const float x = event.button.x;
    const float y = event.button.y;
    const int button = static_cast<int>(event.button.button);

    // Search stays open over wheel/motion, but a click outside its panel
    // dismisses it and then behaves normally (so the same click also places the
    // cursor/selection). A click inside the panel only keeps focus there: the
    // v1 field has no click-to-place text caret.
    if (searchOpen_) {
        const Rect panel = focusedGeometry().searchBarRect(kSearchBarCells);
        const bool inside = panel.contains(static_cast<int>(x),
                                           static_cast<int>(y));
        if (event.button.down) {
            if (inside) {
                searchClickConsumed_ = true;
                dirty_ = true;
                return;
            }
            closeSearch();
        } else if (searchClickConsumed_) {
            searchClickConsumed_ = false;
            return;
        }
    }

    // A click may arrive without a preceding motion at that position (the
    // window can appear under a stationary pointer), so refresh the link under
    // the press/release before routing it.
    updateHoverLink(x, y);

    TabBarOverlay bar;
    buildTabBar(frameWidth(), bar);
    Tab* tab = activeTabModel();

    // A divider drag owns the pointer until its release.
    if (dividerDragActive_) {
        if (button == SDL_BUTTON_LEFT && !event.button.down) {
            endDividerDrag();
        }
        return;
    }
    // A divider press is chrome: left starts a drag, other buttons are
    // consumed so a mouse-reporting application never sees a half click. The
    // context menu owns the pointer while it is open.
    if (!input_.menuOpen()) {
        if (const PaneDivider* divider = dividerUnderPointer(x, y)) {
            if (event.button.down && button == SDL_BUTTON_LEFT) {
                beginDividerDrag(*divider, static_cast<int>(active_));
            }
            return;
        }
    }

    // A press focuses the pane it lands on before the event is routed to it;
    // the same press still reaches that pane's shell.
    int paneId = paneUnderPointer(x, y);
    if (event.button.down && paneId != 0 && tab && paneId != tab->focused) {
        focusPane(paneId);
        tab = activeTabModel();
    }
    // A selection/scrollbar drag owns its pane on the release too.
    if (!event.button.down) {
        if (input_.selectionDragging() && selectionPane_ != 0) {
            paneId = selectionPane_;
        } else if (input_.scrollbarDragging() && tab) {
            paneId = tab->focused;
        }
    }
    const PaneSlot* slot =
        (tab && paneId != 0) ? paneSlot(*tab, paneId) : nullptr;
    TerminalSession* session =
        (tab && paneId != 0) ? tab->session(paneId) : nullptr;

    PointerButtonInput in;
    in.x = x;
    in.y = y;
    if (slot) {
        const GridGeometry geom = paneGeometry(*slot);
        in.cellX = geom.cellX(x);
        in.cellY = geom.cellY(y);
    }
    in.button = button;
    in.down = event.button.down;
    in.clicks = event.button.clicks;
    const uint16_t mods = static_cast<uint16_t>(SDL_GetModState());
    in.mods = mods;
    in.shift = (mods & SDL_KMOD_SHIFT) != 0;
    in.timeMs = SDL_GetTicks();

    const bool inBar =
        bar.height > 0 && in.y >= 0.0f &&
        in.y < static_cast<float>(bar.height);
    if (SDL_getenv("POPTERM_DEBUG_TABS") && in.down &&
        in.button == SDL_BUTTON_LEFT && inBar) {
        int windowW = 0;
        int windowH = 0;
        if (window_) SDL_GetWindowSize(window_, &windowW, &windowH);
        const TabBarHitResult hit = hitTestTabBar(bar, in.x, in.y);
        logInfo("tabbar: window {} logical {} bar {} click {:.1f},{:.1f} -> "
                "hit {} (id {}), gear x={}..{} plus x={}..{}",
                windowW, frameWidth(), bar.height, in.x, in.y,
                std::to_underlying(hit.kind), hit.tabId, bar.gearRect.x,
                bar.gearRect.x + bar.gearRect.w, bar.plusRect.x,
                bar.plusRect.x + bar.plusRect.w);
    }

    MarkerRailOverlay railScratch;
    actionTarget_ = session;
    const PointerScene scene =
        pointerScene(bar, paneId, slot, session, railScratch);
    runActions(event.button.down ? input_.pointerDown(in, scene)
                                 : input_.pointerUp(in, scene));
}

void App::Impl::handleMouseWheel(const SDL_Event& event) {
    const float x = event.wheel.mouse_x;
    const float y = event.wheel.mouse_y;
    TabBarOverlay bar;
    buildTabBar(frameWidth(), bar);
    // The divider is chrome; a wheel notch over it does nothing and must not
    // scroll the pane underneath. The menu owns the wheel while it is open.
    if (!input_.menuOpen() && dividerUnderPointer(x, y) != nullptr) return;

    Tab* tab = activeTabModel();
    const int paneId = paneUnderPointer(x, y);
    const PaneSlot* slot =
        (tab && paneId != 0) ? paneSlot(*tab, paneId) : nullptr;
    TerminalSession* session =
        (tab && paneId != 0) ? tab->session(paneId) : nullptr;

    WheelInput in;
    in.x = x;
    in.y = y;
    in.deltaY = event.wheel.y;
    const uint16_t mods = static_cast<uint16_t>(SDL_GetModState());
    in.mods = mods;
    in.shift = (mods & SDL_KMOD_SHIFT) != 0;
    MarkerRailOverlay railScratch;
    actionTarget_ = session;
    runActions(input_.wheel(
        in, pointerScene(bar, paneId, slot, session, railScratch)));
}

void App::Impl::handleTextEditing(const SDL_Event& event) {
    const std::string_view text = event.edit.text ? event.edit.text : "";
    if (textInput_.setPreedit(text)) dirty_ = true;
}

void App::Impl::clearPreedit() {
    if (!textInput_.preeditActive()) return;
    textInput_.clearPreedit();
    dirty_ = true;
}

// Keeps the native IME candidate window next to the terminal cursor. The
// rectangle is in window points, the same space the renderer uses.
void App::Impl::updateTextInputArea() {
    if (!window_) return;
    // SDL text input is a window-level flag, not a per-focus state; keep it
    // reconciled with the popup's current visibility/focus each loop turn.
    textInput_.sync(textInputDesired());
    const TerminalSession* tab = activeSession();
    const bool hasCursor = tab != nullptr;
    const CursorState cur =
        hasCursor ? tab->engine().cursor() : CursorState{};
    const bool show =
        hasCursor && wc_.isVisible() && focused_ &&
        (searchOpen_ || cur.visible);

    TextInputRect rect{};
    if (show) {
        if (searchOpen_) {
            // Keep the IME candidate window next to the search field while it
            // owns the keyboard.
            const Rect panel = focusedGeometry().searchBarRect(kSearchBarCells);
            rect = TextInputRect{panel.x, panel.y, panel.w, panel.h};
        } else {
            const GridGeometry geom = focusedGeometry();
            const int col = std::clamp(cur.x, 0, std::max(0, geom.cols - 1));
            const int row = std::clamp(cur.y, 0, std::max(0, geom.rows - 1));
            const Rect cell = geom.cellRect(col, row);
            rect = TextInputRect{cell.x, cell.y, cell.w, cell.h};
        }
    }
    textInput_.updateArea(show ? &rect : nullptr);
}

// Context-menu contents for this frame. Every row's label, action and
// enablement rule comes from kMenuEntries; this only evaluates the rules
// against the active tab, the selection and the current window size. Splits
// are enabled only when the focused pane can actually be split, copy needs a
// real selection, close/clear/zoom need a live session. The zoom row's label
// follows the active tab's state.
MenuState App::Impl::menuState() const {
    MenuState state;
    const UiLanguage lang = uiLanguage_;
    const Tab* tab = activeTabModel();
    const bool zoomed = tab != nullptr && tab->zoomedPaneId != 0;

    // A split leaves zoom first, so its preview must measure the pane's real
    // share of the tab, not the zoomed slot.
    PaneLayout hiddenLayout;
    const PaneLayout* layout = nullptr;
    if (tab != nullptr) {
        layout = &tab->layout;
        if (zoomed) {
            hiddenLayout = unzoomedLayout(*tab);
            layout = &hiddenLayout;
        }
    }

    uint16_t mask = 0;
    for (const MenuEntry& entry : kMenuEntries) {
        const size_t index = static_cast<size_t>(entry.item);
        if (entry.item == MenuItem::TogglePaneZoom && zoomed) {
            state.labels[index] = tr(lang, "Restore Pane", "恢复窗格");
        } else {
            state.labels[index] = tr(lang, entry.labelEn, entry.labelZh);
        }

        bool enabled = false;
        switch (entry.enable) {
            case MenuEnableRule::Always:
                enabled = true;
                break;
            case MenuEnableRule::Selection:
                enabled = hasSelection();
                break;
            case MenuEnableRule::SplitRight:
                if (layout != nullptr) {
                    enabled = splitPreview(*layout, tab->focused,
                                           SplitAxis::Columns, kPaneMinCols,
                                           kPaneMinRows)
                                  .ok;
                }
                break;
            case MenuEnableRule::SplitDown:
                if (layout != nullptr) {
                    enabled = splitPreview(*layout, tab->focused,
                                           SplitAxis::Rows, kPaneMinCols,
                                           kPaneMinRows)
                                  .ok;
                }
                break;
            case MenuEnableRule::Session:
                enabled = tab != nullptr &&
                          tab->focusedSession() != nullptr;
                break;
        }
        if (enabled) {
            mask |= static_cast<uint16_t>(1u << static_cast<int>(entry.item));
        }
    }
    state.enabledMask = mask;
    return state;
}

// Panel inputs for the router. Labels can change while the menu is open (a
// language reload): recomputing here keeps rendering and hit-testing in step.
MenuMetrics App::Impl::menuMetrics() const {
    const int cw = std::max(1, renderer_.cellWidth());
    const int ch = std::max(1, renderer_.cellHeight());
    const MenuState state = menuState();
    int widest = 0;
    for (const std::string& label : state.labels) {
        widest = std::max(widest, tabTextWidth(label, cw));
    }
    int ww = cfg_.window.widthPx;
    int wh = cfg_.window.heightPx;
    if (window_ && !SDL_GetWindowSize(window_, &ww, &wh)) {
        ww = cfg_.window.widthPx;
        wh = cfg_.window.heightPx;
    }
    MenuMetrics metrics;
    metrics.cellWidth = cw;
    metrics.cellHeight = ch;
    metrics.widestLabelPx = widest;
    metrics.viewportWidth = ww;
    metrics.viewportHeight = wh;
    metrics.enabledMask = state.enabledMask;
    return metrics;
}

void App::Impl::buildMarkerRail(MarkerRailOverlay& overlay) const {
    overlay.track = Rect{};
    overlay.frame = Rect{};
    overlay.dashes.clear();
    overlay.contentHeight = 0;
    overlay.scrollPx = 0;
    overlay.maxScrollPx = 0;
    overlay.activeAnchorRow = 0;
    overlay.historyLines = 0;
    overlay.hoveredDash = -1;
    const Tab* tab = activeTabModel();
    if (!tab || wc_.isAnimating()) return;
    const TerminalSession* session = tab->focusedSession();
    const PaneSlot* slot = paneSlot(*tab, tab->focused);
    if (!session || !slot) return;
    const VTermEngine& term = session->engine();
    // The marks span is valid only until the next engine mutation: consume
    // it into reusable scratch storage immediately.
    pairRailCommandsInto(term.commandMarks(), railCommandScratch_);
    const std::vector<RailCommand>& commands = railCommandScratch_;
    if (!railVisible(term.modes().altScreen, term.historyLines(), term.rows(),
                     static_cast<int>(commands.size()), slot->cols,
                     cfg_.railShow)) {
        return;
    }
    const int currentRow = term.historyLines() - term.scrollOffset();
    const int activeAnchor = railActiveAnchor(commands, currentRow);
    // A manual ladder scroll stays valid only while the viewport still reads
    // the same command; scrolling the terminal hands control back to the
    // active-centring layout.
    const int scroll =
        railManualAnchorRow_ == activeAnchor ? railManualScrollPx_ : -1;
    layoutMarkerRailInto(overlay, paneGeometry(*slot).railRect(kRailWidthPx),
                         currentRow, commands, scroll);
    overlay.historyLines = term.historyLines();
}

void App::Impl::buildRailTooltip(const MarkerRailOverlay& rail, int windowW,
                                 int windowH, RailTooltip& tooltip) const {
    tooltip.rect = Rect{};
    tooltip.lines.clear();
    tooltip.outputBegin = 0;
    tooltip.outputEnd = 0;
    tooltip.statusIndex = -1;
    tooltip.statusDone = false;
    tooltip.statusExit = 0;
    if (!rail.visible()) return;
    const int hovered = rail.hoveredDash;
    if (hovered < 0 || hovered >= static_cast<int>(rail.dashes.size())) {
        return;
    }
    const TerminalSession* tab = activeSession();
    if (!tab) return;
    const VTermEngine& term = tab->engine();
    const RailDash& dash = rail.dashes[static_cast<size_t>(hovered)];

    // The typed command between B and C, folded to one prefixed line; an
    // empty extraction (content gone, integration gaps, an empty input)
    // leaves that line out. The output tail follows as up to three smaller,
    // dimmer lines, then the finished command's status.
    const std::string commandLine =
        railTooltipCommandLine(term.commandInputText(dash.anchorRow));
    if (!commandLine.empty()) tooltip.lines.push_back(commandLine);
    tooltip.outputBegin = static_cast<int>(tooltip.lines.size());
    const std::string outputTail = tailCommandLines(
        term.commandOutputText(dash.anchorRow), kRailTooltipMaxOutputLines);
    std::vector<std::string> outputLines =
        foldCommandText(outputTail, kRailTooltipMaxCols,
                        kRailTooltipMaxOutputLines);
    for (std::string& line : outputLines) {
        tooltip.lines.push_back(std::move(line));
    }
    tooltip.outputEnd = static_cast<int>(tooltip.lines.size());
    if (dash.done) {
        tooltip.lines.push_back(railStatusText(dash.exitCode, uiLanguage_));
    }

    // Panel size from the same cell metrics the painter lays the text out
    // with. Output lines wear the smaller derived text size, so each line's
    // height and width follow its own variant; the widest line caps at the
    // normal-size fold budget (a wide grapheme can overflow its folded line
    // by one cell).
    const int cellW = std::max(1, renderer_.cellWidth());
    const int cellH = std::max(1, renderer_.cellHeight());
    const bool hasOutput = tooltip.outputEnd > tooltip.outputBegin;
    const int outputCellW =
        hasOutput ? std::max(1, renderer_.cellWidth(TextSize::Small)) : cellW;
    const int outputCellH =
        hasOutput ? std::max(1, renderer_.cellHeight(TextSize::Small)) : cellH;
    int widest = 0;
    int contentH = 0;
    for (int i = 0; i < static_cast<int>(tooltip.lines.size()); ++i) {
        const bool isOutput = railTooltipLineIsOutput(tooltip, i);
        const int lineCellW = isOutput ? outputCellW : cellW;
        const int lineCellH = isOutput ? outputCellH : cellH;
        widest = std::max(
            widest, tabTextWidth(tooltip.lines[static_cast<size_t>(i)],
                                 lineCellW));
        contentH += lineCellH + kRailTooltipLineGapPx;
    }
    widest = std::min(widest, kRailTooltipMaxCols * cellW);
    const int panelH =
        2 * kRailTooltipPaddingPx + contentH - kRailTooltipLineGapPx;

    if (dash.done) {
        tooltip.statusIndex = static_cast<int>(tooltip.lines.size()) - 1;
    }
    tooltip.statusDone = dash.done;
    tooltip.statusExit = dash.exitCode;
    const int panelW = 2 * kRailTooltipPaddingPx + widest;
    // Anchor the card on the hovered row itself: the rail is a list, so the
    // preview belongs beside the mark, not under the pointer. The card opens
    // left over the terminal (the rail is the right-edge chrome).
    tooltip.rect = railTooltipRect(dash.rect, panelW, panelH, windowW,
                                   windowH);
}

PointerScene App::Impl::pointerScene(const TabBarOverlay& bar, int paneId,
                                     const PaneSlot* slot,
                                     TerminalSession* session,
                                     MarkerRailOverlay& railScratch) const {
    PointerScene scene;
    scene.tabBar = &bar;
    scene.menu = menuMetrics();
    scene.windowVisible = wc_.visibility() == Visibility::Visible;
    if (platform_) {
        const PlatformCapabilities current = platform_->capabilities();
        scene.windowMovable =
            current.nativePlacement || current.compositorMove;
    }
    scene.hasTabs = !tabs_.empty();
    const Tab* tab = activeTabModel();
    if (session && slot) {
        const TermModes& modes = session->engine().modes();
        // Raw drag points are classified against the pane's text rect; the
        // router never clamps them into a cell.
        scene.gridTop = slot->grid.y;
        scene.gridBottom = slot->grid.y + slot->grid.h;
        scene.mouseReporting =
            modes.mouseMode != 0 && session->engine().scrollOffset() == 0;
        scene.alternateScreen = modes.altScreen;
        const bool paneFocused = tab && paneId == tab->focused;
        // Chrome exists only on the focused pane. The search panel may stay
        // open: its own click handling runs first, and a click outside it then
        // reaches the bar normally.
        if (paneFocused && !modes.altScreen &&
            session->engine().historyLines() > 0 &&
            wc_.visibility() == Visibility::Visible) {
            const GridGeometry geom = paneGeometry(*slot);
            const ScrollbarMetrics metrics = computeScrollbar(
                geom.scrollbarRect(), session->engine().rows(),
                session->engine().historyLines(),
                session->engine().scrollOffset());
            if (metrics.visible()) scene.scrollbar = metrics;
        }
        // Marker rail: the same build the frame paints, so hover and click
        // hit-test the dashes the user sees. Hidden when the build says so;
        // the router then leaves every interaction untouched.
        if (paneFocused) {
            buildMarkerRail(railScratch);
            if (railScratch.visible()) scene.rail = &railScratch;
        }
    }
    scene.link = hoverLink_ && hoverLinkPane_ == paneId ? &*hoverLink_
                                                        : nullptr;
    return scene;
}

void App::Impl::closeContextMenu() {
    if (input_.closeContextMenu()) dirty_ = true;
}

void App::Impl::runActions(const InputActions& actions) {
    for (const InputAction& action : actions) {
        switch (action.type) {
            case InputActionType::None:
                break;
            case InputActionType::Consume:
                break;
            case InputActionType::MarkDirty:
                dirty_ = true;
                break;
            case InputActionType::BeginWindowMove:
                pendingWindowMove_ = true;
                break;
            case InputActionType::ScrollTabs:
                if (action.delta != 0) {
                    // The router already clamped against the current row; the
                    // next buildTabBar() re-clamps after any width change.
                    tabBarScroll_ =
                        std::clamp(tabBarScroll_ + action.delta, 0,
                                   tabBarMaxScroll_);
                    // The tab under the pointer has moved; clear the hover so
                    // it cannot stick to a tab that is now off-screen.
                    clearTabBarHover();
                    dirty_ = true;
                }
                break;
            case InputActionType::ActivateTab: {
                if (action.tabId == 0) break;
                const int index = tabIndexById(action.tabId);
                if (index >= 0) activateTab(static_cast<size_t>(index));
                break;
            }
            case InputActionType::ActivateTabIndex:
                // activateTab() ignores an index past the tab list; the router
                // already swallowed the chord. Negative indices cannot be
                // produced, but guard the cast anyway.
                if (action.index >= 0) {
                    activateTab(static_cast<size_t>(action.index));
                }
                break;
            case InputActionType::ReorderTab:
                if (action.tabId != 0 && action.index >= 0) {
                    const int source = tabIndexById(action.tabId);
                    if (source >= 0) {
                        reorderTab(static_cast<size_t>(source),
                                   static_cast<size_t>(action.index));
                    }
                }
                break;
            case InputActionType::CloseTab:
                if (action.tabId != 0) {
                    const int index = tabIndexById(action.tabId);
                    if (index >= 0) closeTab(static_cast<size_t>(index));
                } else if (Tab* tab = activeTabModel()) {
                    // The binding closes the focused pane; the last pane
                    // closes the tab (closePane does that).
                    closePane(active_, tab->focused);
                }
                break;
            case InputActionType::NewTab:
                addTab();
                break;
            case InputActionType::ToggleWindowZoom:
                toggleWindowZoom();
                break;
            case InputActionType::HideWindow:
                // Minimize and hide both mean "put the popup away"; the global
                // hotkey or --show brings it back.
                hideWindow();
                break;
            case InputActionType::QuitApp:
                // Same orderly exit as the tray's Quit and the IPC command:
                // the run loop cleanup closes every session.
                running_ = false;
                break;
            case InputActionType::SplitVertical:
                splitFocusedPane(SplitAxis::Columns);
                break;
            case InputActionType::SplitHorizontal:
                splitFocusedPane(SplitAxis::Rows);
                break;
            case InputActionType::FocusPaneLeft:
            case InputActionType::FocusPaneRight:
            case InputActionType::FocusPaneUp:
            case InputActionType::FocusPaneDown: {
                Tab* tab = activeTabModel();
                if (!tab) break;
                PaneDirection dir = PaneDirection::Left;
                switch (action.type) {
                    case InputActionType::FocusPaneRight:
                        dir = PaneDirection::Right;
                        break;
                    case InputActionType::FocusPaneUp:
                        dir = PaneDirection::Up;
                        break;
                    case InputActionType::FocusPaneDown:
                        dir = PaneDirection::Down;
                        break;
                    default:
                        break;
                }
                // A zoomed layout has one slot and no neighbours, so the
                // focus action navigates the split layout underneath. Finding
                // a hidden pane there exits the zoom in focusPane() instead of
                // moving focus to something invisible.
                PaneLayout hiddenLayout;
                const PaneLayout* navLayout = &tab->layout;
                if (tab->zoomedPaneId != 0) {
                    hiddenLayout = unzoomedLayout(*tab);
                    navLayout = &hiddenLayout;
                }
                const int next =
                    focusNeighbor(*navLayout, tab->focused, dir);
                if (next != 0) focusPane(next);
                break;
            }
            case InputActionType::ResizePaneLeft:
                resizeFocusedPane(PaneDirection::Left);
                break;
            case InputActionType::ResizePaneRight:
                resizeFocusedPane(PaneDirection::Right);
                break;
            case InputActionType::ResizePaneUp:
                resizeFocusedPane(PaneDirection::Up);
                break;
            case InputActionType::ResizePaneDown:
                resizeFocusedPane(PaneDirection::Down);
                break;
            case InputActionType::TogglePaneZoom:
                togglePaneZoom();
                break;
            case InputActionType::FontZoomIn:
                zoomFont(kFontZoomStepPx);
                break;
            case InputActionType::FontZoomOut:
                zoomFont(-kFontZoomStepPx);
                break;
            case InputActionType::FontZoomReset:
                resetFontZoom();
                break;
            case InputActionType::OpenSettings:
                openSettings();
                break;
            case InputActionType::OpenSearch:
                openSearch();
                break;
            case InputActionType::SearchNext:
                searchStep(1);
                break;
            case InputActionType::SearchPrev:
                searchStep(-1);
                break;
            case InputActionType::SearchBackspace:
                searchBackspace();
                break;
            case InputActionType::SearchClose:
                closeSearch();
                break;
            case InputActionType::OpenContextMenu:
                // The menu owns the pointer now; the grid link decoration (and
                // its hand cursor) must not stay stuck underneath it.
                clearHoverLink();
                dirty_ = true;
                break;
            case InputActionType::CloseContextMenu:
            case InputActionType::MenuHoverChanged:
                // The router already owns the menu state; the next frame
                // draws it from menuGeometry()/menuHover().
                dirty_ = true;
                break;
            case InputActionType::MenuCopy:
                copySelection();
                break;
            case InputActionType::MenuPaste:
                pasteClipboard();
                break;
            case InputActionType::MenuNewTab:
                addTab();
                break;
            case InputActionType::MenuSplitRight:
                splitFocusedPane(SplitAxis::Columns);
                break;
            case InputActionType::MenuSplitDown:
                splitFocusedPane(SplitAxis::Rows);
                break;
            case InputActionType::MenuClosePane:
                // Same path as the close binding: the focused pane, and the
                // tab itself when it is the last one.
                if (Tab* tab = activeTabModel()) {
                    closePane(active_, tab->focused);
                }
                break;
            case InputActionType::MenuClearScreen:
                clearScreen();
                break;
            case InputActionType::MenuTogglePaneZoom:
                togglePaneZoom();
                break;
            case InputActionType::MenuSettings:
                openSettings();
                break;
            case InputActionType::OpenUrl: {
                // UrlDetect keeps the displayed text; a bare www. address
                // gets its https:// prefix here, at the point of opening.
                const std::string target = linkifiableUrl(action.url);
                if (!target.empty()) {
                    logDebug("url: opening {}", target);
                    if (!SDL_OpenURL(target.c_str())) {
                        logWarn("SDL_OpenURL failed for {}: {}", target.c_str(),
                                SDL_GetError());
                    }
                }
                break;
            }
            case InputActionType::SelectionStart:
                selectionPane_ = activeSession() ? activeSession()->id() : 0;
                selectAt(action.x, action.y, action.clicks);
                break;
            case InputActionType::SelectionUpdate:
                // The router kept the raw pointer and its grid region; a
                // point above/below the grid pins to the edge and starts the
                // 50 ms auto-scroll instead of being clamped to a cell.
                updateSelectionEndpoint(action.pointerX, action.pointerY,
                                        action.region, true);
                break;
            case InputActionType::SelectionFinish:
                if (action.updateEnd) {
                    updateSelectionEndpoint(action.pointerX, action.pointerY,
                                            action.region, false);
                } else {
                    stopSelectionAutoscroll();
                }
                // Copy-on-select runs after the final endpoint is in place. A
                // plain single-cell drag has no content, and empty text is
                // never written.
                copySelectionOnSelect();
                dirty_ = true;
                break;
            case InputActionType::ExtendSelection:
                extendSelection(action.key);
                break;
            case InputActionType::ClearSelection:
                clearSelection();
                break;
            case InputActionType::Copy:
                copySelection();
                break;
            case InputActionType::Paste:
                pasteClipboard();
                break;
            case InputActionType::PastePrimary:
                pasteFrom(VTermEngine::ClipboardTarget::Primary);
                break;
            case InputActionType::ClearScreen:
                clearScreen();
                break;
            case InputActionType::NextTab:
                if (tabs_.size() > 1) {
                    activateTab((active_ + 1) % tabs_.size());
                }
                break;
            case InputActionType::PrevTab:
                if (tabs_.size() > 1) {
                    activateTab(
                        (active_ + tabs_.size() - 1) % tabs_.size());
                }
                break;
            case InputActionType::ForwardMouseMove:
                if (TerminalSession* target =
                        actionTarget_ ? actionTarget_ : activeSession()) {
                    target->engine().mouseMove(action.x, action.y, action.mods);
                }
                break;
            case InputActionType::ForwardMouseButton:
                if (TerminalSession* target =
                        actionTarget_ ? actionTarget_ : activeSession()) {
                    target->engine().mouseButton(action.button, action.down,
                                                 action.mods);
                }
                break;
            case InputActionType::ForwardMouseWheel:
                if (TerminalSession* target =
                        actionTarget_ ? actionTarget_ : activeSession()) {
                    target->engine().mouseWheel(action.steps, action.mods);
                }
                break;
            case InputActionType::AlternateScroll: {
                TerminalSession* target =
                    actionTarget_ ? actionTarget_ : activeSession();
                if (!target) break;
                const uint32_t key = action.steps > 0 ? SDLK_UP : SDLK_DOWN;
                const int count =
                    std::min(action.steps > 0 ? action.steps : -action.steps,
                             10);
                for (int i = 0; i < count; ++i) {
                    target->engine().keyEvent(key, 0, true);
                }
                resetCursorBlink();
                break;
            }
            case InputActionType::ForwardKey:
                // Everything the shell sees brings the live screen back.
                if (TerminalSession* target = activeSession()) {
                    target->engine().scrollToBottom();
                    clearSelection();
                    clearHoverLink();
                    resetCursorBlink();
                    target->engine().keyEvent(action.key, action.mods, true);
                }
                break;
            case InputActionType::ScrollLines: {
                TerminalSession* target =
                    actionTarget_ ? actionTarget_ : activeSession();
                if (!target) break;
                if (target == activeSession()) {
                    scrollByLines(action.lines);
                } else {
                    // A wheel notch over an unfocused pane scrolls that pane;
                    // the app-level hover/selection stay with the focused one.
                    VTermEngine& term = target->engine();
                    const int next = std::clamp(
                        term.scrollOffset() + action.lines, 0,
                        term.historyLines());
                    term.setScrollOffset(next);
                    dirty_ = true;
                }
                break;
            }
            case InputActionType::ScrollbarDrag:
                // The router already mapped the pointer to a scroll offset;
                // setScrollOffset clamps against the current history.
                setScrollOffset(action.offset);
                break;
            case InputActionType::RailJump:
                // The router already clamped the dash anchor against the
                // history depth, putting the mark's prompt row at the
                // viewport top. setScrollOffset keeps a live selection
                // text-anchored, exactly like a bar drag. The jump also
                // dismisses the hover preview: the anchor belongs to the
                // pre-jump frame, so the next pointer motion re-opens it
                // fresh instead of flashing a stale panel.
                setScrollOffset(action.offset);
                railManualScrollPx_ = -1;
                railManualAnchorRow_ = -1;
                if (input_.clearRailHover()) dirty_ = true;
                break;
            case InputActionType::RailScroll: {
                // The router clamped the target against the ladder's visible
                // window. Remember it together with the command the viewport
                // is reading; scrolling the terminal afterwards hands control
                // back to active-centring. The hovered command keeps its
                // identity, so the preview travels with its mark instead of
                // jumping to whatever slid under the pointer.
                const TerminalSession* tab = activeSession();
                if (tab != nullptr) {
                    const VTermEngine& term = tab->engine();
                    const std::vector<RailCommand> commands =
                        pairRailCommands(term.commandMarks());
                    railManualAnchorRow_ = railActiveAnchor(
                        commands, term.historyLines() - term.scrollOffset());
                    railManualScrollPx_ = action.offset;
                }
                dirty_ = true;
                break;
            }
            case InputActionType::ScrollUp:
                scrollByLines(1);
                break;
            case InputActionType::ScrollDown:
                scrollByLines(-1);
                break;
            case InputActionType::ScrollTop:
                scrollByLines(engine().historyLines());
                break;
            case InputActionType::ScrollBottom:
                engine().scrollToBottom();
                clearHoverLink();
                dirty_ = true;
                break;
            case InputActionType::PageUp:
                scrollByLines(std::max(1, rows_ - 1));
                break;
            case InputActionType::PageDown:
                scrollByLines(-std::max(1, rows_ - 1));
                break;
        }
    }
}

void App::Impl::handleEvent(const SDL_Event& event) {
    if (wakeEventType_ != 0 && event.type == wakeEventType_) return;
    if (event.type == SDL_EVENT_QUIT) {
        logDebug("event: SDL quit");
        running_ = false;
        return;
    }
    if (memoryReclaimEventType_ != 0 &&
        event.type == memoryReclaimEventType_) {
        // The one-shot timer fired; the loop's own tick re-evaluates the
        // policy after the whole event batch, so a show in the same batch
        // still cancels the reclaim. Ignore a stale event if a newer timer
        // has already been armed or the timer was cancelled.
        const uint32_t sequence =
            static_cast<uint32_t>(event.user.code) & 0x7FFFFFFFu;
        if (memoryReclaimTimer_ != 0 &&
            sequence == (memoryReclaimTimerSeq_ & 0x7FFFFFFFu)) {
            memoryReclaimTimer_ = 0;
            memoryReclaimTimerDueMs_ = 0;
        }
        return;
    }

    // Display added/removed/moved/usable-bounds events carry no window and
    // resolve to eventWindow == nullptr, but they still change the usable
    // area the controller clamps and zooms against. Handle them before the
    // null-window early return.
    SDL_Window* eventWindow = SDL_GetWindowFromEvent(&event);
    const bool displayEvent = isDisplayChangeEvent(event.type);
    if (displayEvent) refreshDisplayState();
    // The settings window is a separate top-level window: its input belongs to
    // ImGui, and the terminal keeps receiving its own input behind it. A
    // window destroyed earlier in this batch (settings closes on Esc/×) can
    // still have events queued; SDL cannot resolve them to a window, and they
    // must not act on the terminal that is now in front.
    if (!eventWindow) {
        // Global notifications we do not act on (theme, locale, and display
        // events already refreshed above).
        return;
    }
    if (settingsOpen_ && eventWindow == settings_.window()) {
        handleSettingsEvent(event);
        return;
    }

    // Moving the window to a display with another backing scale changes the
    // device pixel ratio, and switching displays can change the usable bounds
    // even at the same scale; both need the controller and atlas refreshed.
    if (isWindowDisplayChangeEvent(event.type)) {
        logDebug("display: display, scale or pixel size changed");
        refreshDisplayState();
    }
    if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
        logDebug("event: window close requested; hiding");
    }
    if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED ||
        event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        logDebug("window: focus {}",
                 event.type == SDL_EVENT_WINDOW_FOCUS_GAINED ? "gained"
                                                             : "lost");
    }

    // No live session (last tab closed while the window is still animating
    // out): keep the window plumbing responsive but touch no engine. Settings
    // creation and tab shortcuts still work here, which is what lets a stranded
    // popup recover.
    if (tabs_.empty()) {
        switch (event.type) {
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                hideWindow();
                break;
            case SDL_EVENT_KEY_DOWN:
                handleKeyDown(event);
                dirty_ = true;
                break;
            case SDL_EVENT_WINDOW_RESIZED:
                onWindowResized(event.window.data1, event.window.data2);
                break;
            case SDL_EVENT_WINDOW_FOCUS_GAINED:
                focused_ = true;
                wc_.focusGained();
                // No tab owns text input; syncTextInput() would not start it.
                syncTextInput();
                dirty_ = true;
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                focused_ = false;
                closeContextMenu();
                clearHoverLink();
                // A tab-bar drag can start even with no live session (the
                // strip still owns the gear/plus); do not let it stick.
                cancelWindowMove();
                cancelDividerDrag();
                resetTextInputContext();
                if (cfg_.hideOnFocusLoss) focusHidePending_ = true;
                dirty_ = true;
                break;
            case SDL_EVENT_WINDOW_SHOWN:
            case SDL_EVENT_WINDOW_EXPOSED:
                dirty_ = true;
                break;
            default:
                break;
        }
        return;
    }

    switch (event.type) {
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            // Closing the popup hides it; the resident process keeps running.
            hideWindow();
            break;

        case SDL_EVENT_KEY_DOWN:
            handleKeyDown(event);
            dirty_ = true;
            break;

        case SDL_EVENT_KEY_UP: {
            // A release whose press the search field owned is swallowed even
            // if the field has closed since (Escape closes it on key-down), so
            // the shell never receives an orphan key-up. The field staying
            // open keeps owning every release.
            const SDL_Keycode key = event.key.key;
            const auto pending =
                std::find(pendingTextKeys_.begin(), pendingTextKeys_.end(), key);
            if (pending != pendingTextKeys_.end()) {
                pendingTextKeys_.erase(pending);
            }
            const auto owned =
                std::find(searchConsumedKeys_.begin(),
                          searchConsumedKeys_.end(), key);
            const bool pressOwned = owned != searchConsumedKeys_.end();
            if (keyUpOwnedBySearch(searchOpen_, pressOwned)) {
                if (pressOwned) searchConsumedKeys_.erase(owned);
                break;
            }
            engine().keyEvent(key, static_cast<uint16_t>(event.key.mod),
                              false);
            break;
        }

        case SDL_EVENT_TEXT_INPUT: {
            if (!textInput_.acceptsTextEvent(event.text.timestamp)) {
                // Queued before the last context reset (pane/tab/search/hide):
                // must not land in the new context.
                logDebug("ime: dropped stale commit");
                break;
            }
            // An IME commit is real user text even when a chord was pressed
            // just before it; capture the flag before clearing the preedit.
            const bool imeCommit = textInput_.preeditActive();
            textInput_.clearPreedit();
            if (searchOpen_) {
                // The search field owns committed text; the PTY never sees it.
                pendingTextKeys_.clear();
                if (event.text.text) searchAppend(event.text.text);
                dirty_ = true;
                break;
            }
            if (textInputConsumedByBinding(searchOpen_, imeCommit,
                                           pendingTextKeys_.size())) {
                // The binding already handled this key; drop the composed
                // character macOS emitted for the same press.
                pendingTextKeys_.erase(pendingTextKeys_.begin());
                dirty_ = true;
                break;
            }
            // A forwarded text event means no chord is waiting for it.
            pendingTextKeys_.clear();
            if (event.text.text) {
                engine().scrollToBottom();
                engine().textInput(event.text.text);
                resetCursorBlink();
            }
            dirty_ = true;
            break;
        }

        case SDL_EVENT_TEXT_EDITING:
            if (!textInput_.acceptsTextEvent(event.edit.timestamp)) {
                logDebug("ime: dropped stale preedit");
                break;
            }
            // The search bar shows committed text only; swallowing preedit
            // here keeps the terminal's IME overlay from appearing while the
            // search field owns the keyboard. Composition still commits
            // through SDL_EVENT_TEXT_INPUT.
            if (searchOpen_) {
                clearPreedit();
                break;
            }
            handleTextEditing(event);
            break;

        case SDL_EVENT_MOUSE_MOTION:
            handleMouseMotion(event);
            break;

        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            handleMouseButton(event);
            break;

        case SDL_EVENT_MOUSE_WHEEL:
            handleMouseWheel(event);
            break;

        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            focused_ = true;
            engine().focusEvent(true);
            attentionActive_ = false;
            wc_.focusGained();
            syncTextInput();
            dirty_ = true;
            break;

        case SDL_EVENT_WINDOW_FOCUS_LOST:
            focused_ = false;
            engine().focusEvent(false);
            closeContextMenu();
            clearHoverLink();
            cancelWindowMove();
            // Stop (zwp_text_input_v3.disable+commit on Wayland), drop local
            // preedit, arm the stale-event barrier and clear the candidate
            // area; no restart while unfocused.
            resetTextInputContext();
            dirty_ = true;
            if (cfg_.hideOnFocusLoss) {
                // Decided after the event batch drains: focus may be moving to
                // the settings window rather than leaving the app.
                focusHidePending_ = true;
            }
            break;

        case SDL_EVENT_WINDOW_RESIZED:
            onWindowResized(event.window.data1, event.window.data2);
            break;

        case SDL_EVENT_WINDOW_SHOWN:
        case SDL_EVENT_WINDOW_EXPOSED:
            dirty_ = true;
            break;

        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            // No motion event follows a leave, so the underline would stay
            // painted until the pointer came back.
            clearHoverLink();
            if (input_.clearScrollbarHover()) dirty_ = true;
            if (input_.clearRailHover()) dirty_ = true;
            break;

        default:
            break;
    }
}

void App::Impl::loadBindings() {
    auto parse = [](const std::string& text, const char* name,
                    const std::string& fallback, HotkeySpec* out) {
        std::string err;
        if (!parseBindingOrFallback(text, fallback, out, &err)) {
            logWarn("keys.{}: invalid '{}' ({}); using {}", name, text.c_str(),
                    err.c_str(), fallback.c_str());
        }
    };

    // One row per [keys] binding: the config member, the schema key (used in
    // the warning) and the parsed target. Defaults come from Config{}; there
    // is no second copy of the platform-dependent chords here.
    struct Binding {
        std::string Config::*setting;
        const char* name;
        HotkeySpec InputBindings::*target;
    };
    static constexpr Binding kBindings[] = {
        {&Config::keyScrollUp, "scroll_up", &InputBindings::scrollUp},
        {&Config::keyScrollDown, "scroll_down", &InputBindings::scrollDown},
        {&Config::keyPageUp, "page_up", &InputBindings::pageUp},
        {&Config::keyPageDown, "page_down", &InputBindings::pageDown},
        {&Config::keyScrollTop, "scroll_top", &InputBindings::scrollTop},
        {&Config::keyScrollBottom, "scroll_bottom", &InputBindings::scrollBottom},
        {&Config::keyCopy, "copy", &InputBindings::copy},
        {&Config::keyPaste, "paste", &InputBindings::paste},
        {&Config::keySettings, "settings", &InputBindings::settings},
        {&Config::keySearch, "search", &InputBindings::search},
        {&Config::keyNewTab, "new_tab", &InputBindings::newTab},
        {&Config::keyCloseTab, "close_tab", &InputBindings::closeTab},
        {&Config::keyNextTab, "next_tab", &InputBindings::nextTab},
        {&Config::keyPrevTab, "prev_tab", &InputBindings::prevTab},
        {&Config::keyToggleZoom, "toggle_zoom", &InputBindings::toggleZoom},
        {&Config::keyMinimizeWindow, "minimize_window",
         &InputBindings::minimizeWindow},
        {&Config::keyHideWindow, "hide_window", &InputBindings::hideWindow},
        {&Config::keyQuitApp, "quit_app", &InputBindings::quitApp},
        {&Config::keySplitVertical, "split_vertical",
         &InputBindings::splitVertical},
        {&Config::keySplitHorizontal, "split_horizontal",
         &InputBindings::splitHorizontal},
        {&Config::keyFocusPaneLeft, "focus_pane_left",
         &InputBindings::focusPaneLeft},
        {&Config::keyFocusPaneRight, "focus_pane_right",
         &InputBindings::focusPaneRight},
        {&Config::keyFocusPaneUp, "focus_pane_up", &InputBindings::focusPaneUp},
        {&Config::keyFocusPaneDown, "focus_pane_down",
         &InputBindings::focusPaneDown},
        {&Config::keyResizePaneLeft, "resize_pane_left",
         &InputBindings::resizePaneLeft},
        {&Config::keyResizePaneRight, "resize_pane_right",
         &InputBindings::resizePaneRight},
        {&Config::keyResizePaneUp, "resize_pane_up",
         &InputBindings::resizePaneUp},
        {&Config::keyResizePaneDown, "resize_pane_down",
         &InputBindings::resizePaneDown},
        {&Config::keyTogglePaneZoom, "toggle_pane_zoom",
         &InputBindings::togglePaneZoom},
        {&Config::keyClearScreen, "clear_screen",
         &InputBindings::clearScreen},
        {&Config::keyFontZoomIn, "font_zoom_in",
         &InputBindings::fontZoomIn},
        {&Config::keyFontZoomOut, "font_zoom_out",
         &InputBindings::fontZoomOut},
        {&Config::keyFontZoomReset, "font_zoom_reset",
         &InputBindings::fontZoomReset},
    };
    const Config& defaults = defaultConfig();
    for (const Binding& binding : kBindings) {
        parse(cfg_.*(binding.setting), binding.name,
              defaults.*(binding.setting), &(bindings_.*(binding.target)));
        const HotkeySpec& parsed = bindings_.*(binding.target);
        if (parsed.key != 0) {
            logDebug("keys.{}: {}", binding.name, hotkeyToString(parsed));
        }
    }
}

void App::Impl::applyWindowChrome() {
    if (!window_ || !platform_) return;
    platform_->applyWindowChrome(window_, cfg_.window.cornerRadiusPx,
                                 cfg_.window.shadow);
    // The borderless settings window draws its own rounded card; the platform
    // chrome supplies the matching native shadow/clip and, on macOS, the wide
    // edge-resize overlay.
    if (settingsOpen_ && settings_.window()) {
        platform_->applyWindowChrome(settings_.window(),
                                     SettingsWindow::kCornerRadius,
                                     cfg_.window.shadow);
    }
    dirty_ = true;
}

std::string App::Impl::configPath() const {
    return cfg_.path.empty() ? Config::defaultPath() : cfg_.path;
}

ShellIntegrationEnv App::Impl::shellIntegrationEnv() const {
    ShellIntegrationEnv env;
    const char* shellEnv = std::getenv("SHELL");
    env.shell = resolveShellProgram(cfg_.shell, shellEnv ? shellEnv : "");
    env.configPath = configPath();
    if (const char* home = std::getenv("HOME")) env.home = home;
    if (const char* zdotdir = std::getenv("ZDOTDIR")) env.zdotdir = zdotdir;
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME")) {
        env.xdgConfigHome = xdg;
    }
    return env;
}

void App::Impl::runShellIntegrationInstall() {
    const ShellIntegrationEnv env = shellIntegrationEnv();
    auto installed = installShellIntegration(env);
    ShellIntegrationState state = probeShellIntegration(env);
    if (!installed) {
        const std::string error = installed.error().message;
        logWarn("shell integration: install failed: {}", error.c_str());
        state.error = error;
    } else {
        logInfo("shell integration: installed for {} (rc {}, script {})",
                state.shellName.c_str(), installed->rcPath.c_str(),
                installed->scriptPath.c_str());
    }
    settings_.setShellIntegrationState(state);
    dirty_ = true;
}

void App::Impl::openSettings(std::string_view activationToken,
                             SettingsTab initialTab) {
    if (!window_ || !sdlRenderer_) return;
    if (settingsOpen_) {
        if (initialTab != SettingsTab::Appearance) {
            settings_.selectTab(initialTab);
        }
        if (settings_.window()) {
            const std::string token(activationToken);
            if (attemptActivation(settings_.window(), token)) {
                pendingSettingsActivationToken_.clear();
            } else if (!token.empty()) {
                pendingSettingsActivationToken_ = token;
            }
        }
        return;
    }
    // A tab-bar drag that was in flight (e.g. opened by a hotkey chord while
    // the button was held) must not continue under the new window.
    cancelWindowMove();
    // Settings is the final activation target: do not let the popup behind it
    // consume a token meant for the panel.
    pendingPopupActivationToken_.clear();
    pendingSettingsActivationToken_.clear();

    const int64_t start = benchEnabled_ ? steadyNs() : 0;
    // Anchor on the popup's resting rect, not its current one: opening
    // settings can start a show from a hidden or mid-animation state. The
    // panel fits inside that rect and centres on it.
    const Rect anchor = wc_.targetRect();
    Rect bounds{};
    if (platform_) bounds = platform_->usableBoundsForRect(anchor);
    // Refresh before init/createHost so the panel's disabled rows and the
    // host window's stacking match the current backend.
    settings_.setCapabilities(settingsCapabilities());
    if (auto init = settings_.init(cfg_, bounds, anchor,
                                   cfg_.window.alwaysOnTop);
        !init) {
        logWarn("settings: {}", init.error().message.c_str());
        return;
    }
    if (benchEnabled_ && start != 0) {
        logInfo("bench: settings-ui init {:.1f} ms",
                static_cast<double>(steadyNs() - start) / 1e6);
    }

    applyWindowIcon(settings_.window());
    settingsSnapshot_ = cfg_;
    settingsDraft_ = cfg_;
    settings_.open(cfg_, initialTab);
    settings_.setUpdateState(updateService_ ? updateService_->state()
                                            : UpdateUiState{});
    settings_.setShellIntegrationState(
        probeShellIntegration(shellIntegrationEnv()));
    settingsOpen_ = true;
    settingsFocused_ = false;
    focusHidePending_ = false;
    // Apply the borderless window's rounded clip/shadow before it is shown.
    applyWindowChrome();
    input_.clearTabBarPress();
    cancelDividerDrag();
    logInfo("settings window opened");
    clearTabBarHover();
    clearHoverLink();
    resetClickState();
    closeContextMenu();
    closeSearch(false);
    // Cancel the terminal's composition and stop its text input while the
    // settings window owns the keyboard; closeSettings() restores it.
    resetTextInputContext();
    noteShowRequest();
    // Keep the popup on screen behind the settings window: font, theme and
    // padding changes are previewed there. show() also cancels a queued
    // prompt-show.
    wc_.show();
    // Wayland ignores SDL_SetWindowPosition for ordinary toplevels. Making the
    // settings panel a child of the popup lets the compositor place it as a
    // transient window instead of dropping it at the session's default spot.
    // A backend that can place its own toplevel (X11, macOS) keeps using the
    // position passed to createHost().
    if (platform_ && !platform_->capabilities().nativePlacement &&
        settings_.window() != nullptr) {
        if (!SDL_SetWindowParent(settings_.window(), window_)) {
            logWarn("settings: SDL_SetWindowParent failed: {}",
                    SDL_GetError());
        }
    }
    settings_.show();
    if (!attemptActivation(settings_.window(), activationToken) &&
        !activationToken.empty()) {
        // SDL delays showing a child window until its parent is mapped, so
        // the settings window may still have only a wl_surface and no
        // xdg_toplevel here. Keep the token and retry from the loop instead
        // of losing it on a bare surface.
        pendingSettingsActivationToken_.assign(activationToken);
        logDebug("settings: holding activation token until its Wayland "
                 "toplevel is ready");
    }
    dirty_ = true;
}

void App::Impl::closeSettings(bool focusTerminal) {
    // A pending token belongs to the panel that is going away and must not
    // be applied after its window is destroyed.
    pendingSettingsActivationToken_.clear();
    // The press state refers to UI that is no longer on screen; never let it
    // swallow the next terminal release.
    input_.clearTabBarPress();
    clearTabBarHover();
    if (!settingsOpen_) return;
    settingsOpen_ = false;
    settingsFocused_ = false;
    focusHidePending_ = false;
    logDebug("settings window closed");
    // Free the ImGui context, its (curated) font atlas and the host window
    // now rather than keeping them resident for the whole process. The next
    // open lazily builds fresh ones; the SDL3 backend supports init/shutdown
    // cycling.
    settings_.shutdown();
    // The panel's copies of the config are no longer live; drop their string
    // buffers so repeated open/close does not accumulate peak capacity.
    Config emptySnapshot;
    Config emptyDraft;
    std::swap(settingsSnapshot_, emptySnapshot);
    std::swap(settingsDraft_, emptyDraft);
    noteMemoryActivity();
    // Arm the stale-event barrier and reconcile text input with the popup's
    // current focus; hide paths pass false and must not restart input.
    if (focusTerminal) {
        resetTextInputContext();
    } else {
        suspendTextInput();
    }
    dirty_ = true;
    // Closing the settings window normally hands the keyboard back to the
    // popup, which is still on screen for live preview. Hide paths pass false
    // because the popup is about to animate out. No fresh compositor token
    // exists for a close, so this raise is best-effort (logged once on
    // Wayland when it goes through the no-token path).
    if (focusTerminal && window_ && wc_.isVisible() && !wc_.isAnimating()) {
        logDebug("settings: returning focus to popup (best-effort; no fresh "
                 "activation token)");
        raiseWindow();
    }
    // Settings may be the only content left after the last tab closed.
    if (focusTerminal && tabs_.empty() &&
        wc_.visibility() != Visibility::Hidden) {
        hideWindow();
    }
}

bool App::Impl::appFocused() const {
    return appHasFocus(focused_, settingsOpen_, settingsFocused_);
}

SettingsCapabilities App::Impl::settingsCapabilities() const {
    SettingsCapabilities caps;
    if (platform_) {
        const PlatformCapabilities p = platform_->capabilities();
        caps.alwaysOnTop = p.alwaysOnTop;
        caps.nativePlacement = p.nativePlacement;
        caps.windowChrome = p.windowChrome;
        caps.notifications = p.notifications;
        caps.audibleBell = p.audibleBell;
    } else {
        caps.alwaysOnTop = false;
        caps.nativePlacement = false;
        caps.windowChrome = false;
        caps.notifications = false;
        caps.audibleBell = false;
    }
    caps.windowAlpha = wc_.capabilities().windowAlpha;
    caps.rendererWindowEffects = renderer_.windowEffectsSupported();
    return caps;
}

void App::Impl::handleSettingsEvent(const SDL_Event& event) {
    switch (event.type) {
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            // The system close button only closes the settings window; the
            // popup behind it keeps running.
            closeSettings();
            return;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            settingsFocused_ = true;
            attentionActive_ = false;
            // Cancels a hide deadline armed while focus was elsewhere.
            wc_.focusGained();
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            settingsFocused_ = false;
            if (cfg_.hideOnFocusLoss) focusHidePending_ = true;
            break;
        default:
            break;
    }
    // Hotkey capture, text editing and hover state live in the panel.
    settings_.processEvent(event);
}

void App::Impl::evaluateFocusLoss(uint64_t nowMs) {
    focusHidePending_ = false;
    if (!cfg_.hideOnFocusLoss || appFocused()) return;
    if (cfg_.hideDelayMs > 0) {
        logDebug("window: focus lost; hiding in {} ms", cfg_.hideDelayMs);
        wc_.focusLost(nowMs, cfg_.hideDelayMs);
    } else {
        hideWindow();
    }
}

bool App::Impl::applySettings() {
    const std::string path = configPath();
    // Use the language the user is editing in, not the still-active one:
    // switching to Chinese and failing must say so in Chinese.
    const UiLanguage language = resolveUiLanguage(settingsDraft_.language);
    const std::string problem =
        validateSettings(&settingsDraft_, language == UiLanguage::Chinese,
                         path);
    if (!problem.empty()) {
        logWarn("settings: validation failed: {}", problem);
        settings_.setStatus(problem);
        dirty_ = true;
        return false;
    }

    const auto updates = settingsDraft_.diff(settingsSnapshot_);
    if (!updates.empty()) {
        for (const auto& [key, value] : updates) {
            logDebug("settings: {} = {}", key, value);
        }
        if (auto patched = Config::patchFile(path, updates); !patched) {
            logWarn("settings: save failed: {}",
                    patched.error().message.c_str());
            settings_.setStatus(
                std::string(tr(language, "Save failed: ", "保存失败：")) +
                patched.error().message);
            dirty_ = true;
            return false;
        }
        settingsSnapshot_ = settingsDraft_;
        applyConfig(settingsDraft_);
        logInfo("settings applied to {} ({} change{})", path.c_str(),
                updates.size(), updates.size() == 1 ? "" : "s");
    }
    settings_.setStatus({});
    dirty_ = true;
    return true;
}

void App::Impl::applyConfig(Config next) {
    const UiLanguage oldLanguage = uiLanguage_;
    // A changed [font] size is an explicit choice: drop the session-local zoom
    // so the new configured size takes effect. Any other key keeps the zoom.
    const bool fontPxChanged = next.font.px != cfg_.font.px;
    const bool shellChanged = next.shell != cfg_.shell;
    cfg_ = std::move(next);
    if (fontPxChanged) fontZoomPx_ = 0;
    if (settingsOpen_) settings_.reloadFonts(cfg_.uiFont);
    if (settingsOpen_ && shellChanged) {
        settings_.setShellIntegrationState(
            probeShellIntegration(shellIntegrationEnv()));
    }
    const UiLanguage newLanguage = resolveUiLanguage(cfg_.language);
    uiLanguage_ = newLanguage;

    logDebug("config: shell='{}', font='{}' {}px, theme='{}', window={}x{}, "
             "opacity={:.2f}, hideOnFocusLoss={}",
             cfg_.shell.empty() ? "$SHELL" : cfg_.shell.c_str(),
             cfg_.font.path.empty() ? "(default)" : cfg_.font.path.c_str(),
             cfg_.font.px,
             cfg_.themeFile.empty() ? cfg_.themeName.c_str()
                                    : cfg_.themeFile.c_str(),
             cfg_.window.widthPx, cfg_.window.heightPx,
             static_cast<double>(cfg_.window.opacity), cfg_.hideOnFocusLoss);

    const VTermEngine::OptionKeyMode optionMode =
        resolveOptionKeyMode(kIsMacOS, cfg_.macOptionAsMeta);
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        for (auto& [paneId, session] : tab->sessions) {
            session->engine().setOptionKeyMode(optionMode);
            session->engine().setScrollbackLimit(
                static_cast<size_t>(std::max(0, cfg_.scrollbackBytes)));
            session->engine().setCursorDefaults(cfg_.cursorShape,
                                                cfg_.cursorBlink);
            // A reload must not lose the OSC 52 wiring; the hook reset is
            // cheap and keeps re-initialised engines consistent.
            session->engine().setClipboardHooks(clipboard_.writer(),
                                                clipboard_.reader());
            session->engine().setOsc52Mode(cfg_.osc52);
        }
    }
#if defined(__APPLE__)
    // SDL documents this hint as settable at any time. Whether composition
    // changes immediately without a restart still needs manual verification
    // on a Mac; the docs do not promise it.
    setMacOptionAsAltHint(cfg_.macOptionAsMeta);
#endif
    loadBindings();
    clearSelection();
    clearHoverLink();
    // Menu labels are localized: recomputing happens every frame, but a
    // language switch also invalidates the position the user opened it at.
    if (oldLanguage != newLanguage) closeContextMenu();
    // Font metrics / padding / tab-bar height may have moved every tab rect.
    clearTabBarHover();
    resetClickState();
    input_.clearTabBarPress();
    textInput_.invalidateArea();

    renderer_.setTheme(cfg_.theme);

    if (auto font = renderer_.setFont(displayFont()); !font) {
        logWarn("font reload failed: {}", font.error().message.c_str());
    }

    wc_.setSpec(cfg_.window);
    // A settings apply may re-anchor the window (placement/margin); a snap
    // queued by an earlier drag must not pin it again.
    resizeSnapDeadlineMs_.reset();
    applyWindowChrome();
    // The settings window mirrors the popup's stacking so the always-on-top
    // terminal cannot bury it.
    if (settingsOpen_ && alwaysOnTopSupported_) {
        settings_.setAlwaysOnTop(cfg_.window.alwaysOnTop);
    }
    registerHotkey();

    // Font metrics, padding and the tab bar height may have changed the grid
    // and the resize floor. Grow a window that fell below the new minimum
    // before measuring it.
    {
        const WindowSize min = minimumWindowSize();
        WindowController::enforceMinimumContentSize(window_, min.w, min.h);
    }
    int w = 0;
    int h = 0;
    if (SDL_GetWindowSize(window_, &w, &h)) {
        computeGrid(w, h);
        resizePanes();
        // A visible window keeps its rect. The gap between its size and whole
        // cell content is normal; snapping to the grid on every change would
        // floor that gap away, and the next edit would measure the smaller
        // window and floor again, walking it down to the minimum while the
        // user drags a font-size or line-height slider. The grid reflows
        // instead, exactly like font zoom.
        if (wc_.visibility() == Visibility::Hidden) {
            // Nothing is on screen: the resting rect is the size the window
            // already has after the minimum check, so the next show lands
            // where the window is instead of shrinking it to the grid.
            wc_.setContentSize(w, h);
            updateLogicalPresentation(w, h);
        }
    }

    // Font metrics, the tab-bar height, or the strip visibility can change
    // every tab's width; drop the old offset and keep the active tab in view.
    tabBarScroll_ = 0;
    tabBarMaxScroll_ = 0;
    if (!tabs_.empty()) revealTabInBar(tabs_[active_]->id);

    for (const std::unique_ptr<Tab>& tab : tabs_) {
        for (auto& [paneId, session] : tab->sessions) {
            session->engine().markAllDirty();
        }
    }
    warnIfAudibleUnavailable();
    noteMemoryActivity();
    applyUpdateConfig();
    dirty_ = true;
}

void App::Impl::applyUpdateConfig() {
    if (!updateService_) return;
    auto url = resolveUpdateManifestUrl(cfg_);
    if (!url) {
        logWarn("update: {}", url.error().message.c_str());
        updateService_->setConfig(cfg_.updateCheck, "");
        return;
    }
    updateService_->setConfig(cfg_.updateCheck, *url);
}

void App::Impl::recallWindow(std::string_view activationToken) {
    logDebug("window: recall visible popup");
    // show() on a visible window is a no-op except for the summon clamp: it
    // pulls a pinned rect that drifted off its display back into view, which
    // is what "the popup came back" has to mean for an off-screen window.
    wc_.show();
    raiseWindow(activationToken);
}

void App::Impl::raiseWindow(std::string_view activationToken) {
    if (!window_) return;
    // hide_on_focus_loss may have armed a deadline when the user clicked
    // another app; the summon disarms it so the deadline cannot hide the
    // window moments after it was brought forward.
    wc_.focusGained();
    if (!attemptActivation(window_, activationToken) &&
        !activationToken.empty()) {
        pendingPopupActivationToken_.assign(activationToken);
    }
    dirty_ = true;
}

bool App::Impl::attemptActivation(SDL_Window* window,
                                  std::string_view activationToken) {
    if (!window) return true;
    const ActivationOutcome outcome =
        platform_ ? platform_->activateWindow(window, activationToken)
                  : ActivationOutcome::Unavailable;
    if (keepPendingActivationToken(outcome)) {
        logDebug("activation: Wayland toplevel not ready; keeping token "
                 "pending");
        return false;
    }
    if (outcome == ActivationOutcome::Sent) {
        logDebug("activation: sent activation token via xdg_activation_v1");
        return true;
    }
    // Unavailable: no token, no xdg-activation protocol, or no wayland-client
    // build. SDL_RaiseWindow can report success on Wayland without the
    // compositor granting focus, so this is explicitly best-effort.
    if (!activationToken.empty()) {
        logInfo("activation: activation token could not be applied "
                "(xdg-activation unavailable); falling back to best-effort "
                "focus");
    } else {
        noteBestEffortWaylandFocus();
    }
    if (!SDL_RaiseWindow(window)) {
        logWarn("SDL_RaiseWindow failed: {}", SDL_GetError());
    }
    if (platform_ && platform_->capabilities().activateApp) {
        platform_->activateApp();
    }
    return true;
}

void App::Impl::tickPendingActivation() {
    auto applyPending = [this](std::string& pending, SDL_Window* target) {
        if (pending.empty() || !target) return;
        const std::string token = pending;
        if (attemptActivation(target, token)) pending.clear();
    };
    if (!settingsOpen_ || !settings_.window()) {
        pendingSettingsActivationToken_.clear();
    } else {
        applyPending(pendingSettingsActivationToken_, settings_.window());
    }
    if (!window_ || settingsOpen_) {
        pendingPopupActivationToken_.clear();
    } else if (wc_.isVisible()) {
        applyPending(pendingPopupActivationToken_, window_);
    }
}

void App::Impl::tickMemoryReclaim(uint64_t nowMs) {
    const bool hidden = wc_.visibility() == Visibility::Hidden &&
                        !settingsOpen_ && !wc_.isPendingShow();
    memoryReclaimer_.setHidden(hidden, nowMs);
    if (memoryReclaimer_.due(nowMs)) {
        reclaimIdleMemory(memoryReclaimer_.deepDue(nowMs));
        memoryReclaimer_.noteReclaimed(nowMs);
    }
    syncMemoryReclaimTimer(nowMs);
}

void App::Impl::reclaimIdleMemory(bool deep) {
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        for (const auto& [paneId, session] : tab->sessions) {
            (void)paneId;
            session->engine().releaseIdleMemory();
        }
    }
    // Batch/atlas-adjacent buffers are reallocated by the next frame, so they
    // wait for the deep-idle revisit: a quick hide/show keeps its frame
    // capacity and the wake path never pays for re-growing it.
    if (deep && rendererReady_) renderer_.releaseIdleMemory();
    releaseHeapPages();
    logDebug("memory: idle reclaim ({} tab(s), deep={})", tabs_.size(),
             deep ? "yes" : "no");
}

void App::Impl::syncMemoryReclaimTimer(uint64_t nowMs) {
    const std::optional<uint64_t> deadline =
        memoryReclaimer_.nextDeadlineMs();
    if (!deadline) {
        cancelMemoryReclaimTimer();
        return;
    }
    if (memoryReclaimTimer_ != 0 && memoryReclaimTimerDueMs_ == *deadline) {
        return;
    }
    cancelMemoryReclaimTimer();
    if (memoryReclaimEventType_ == 0) {
        memoryReclaimEventType_ = SDL_RegisterEvents(1);
        if (memoryReclaimEventType_ == 0 ||
            memoryReclaimEventType_ == static_cast<Uint32>(-1)) {
            memoryReclaimEventType_ = 0;
            logWarn("memory: SDL_RegisterEvents failed: {}", SDL_GetError());
            return;
        }
    }
    const uint64_t delayMs = *deadline > nowMs ? *deadline - nowMs : 0;
    const Uint32 interval = static_cast<Uint32>(
        std::clamp<uint64_t>(delayMs, 1, 0x7FFFFFFFull));
    const uint32_t sequence = ++memoryReclaimTimerSeq_;
    const uintptr_t userdata =
        (static_cast<uintptr_t>(sequence) << 16) |
        static_cast<uintptr_t>(memoryReclaimEventType_ & 0xFFFFu);
    memoryReclaimTimer_ = SDL_AddTimer(
        interval, &pushMemoryReclaimEvent, reinterpret_cast<void*>(userdata));
    if (memoryReclaimTimer_ == 0) {
        logWarn("memory: SDL_AddTimer failed: {}", SDL_GetError());
        return;
    }
    memoryReclaimTimerDueMs_ = *deadline;
}

void App::Impl::cancelMemoryReclaimTimer() {
    if (memoryReclaimTimer_ != 0) {
        (void)SDL_RemoveTimer(memoryReclaimTimer_);
        memoryReclaimTimer_ = 0;
    }
    memoryReclaimTimerDueMs_ = 0;
    ++memoryReclaimTimerSeq_;
}

void App::Impl::noteMemoryActivity() {
    if (wc_.visibility() == Visibility::Hidden) {
        memoryReclaimer_.noteActivity(SDL_GetTicks());
    }
}

void App::Impl::noteBestEffortWaylandFocus() {
    if (notedBestEffortFocus_) return;
    const char* driver = SDL_GetCurrentVideoDriver();
    if (driver == nullptr || std::string_view(driver) != "wayland") return;
    notedBestEffortFocus_ = true;
    logInfo("activation: no compositor token; focus is best-effort on Wayland "
            "(tray, no-token IPC, or settings close)");
}

// The router reports the 4 pt threshold crossing; from here App owns the
// move. Anchoring at the crossing (not at the press) means the window starts
// where it already is and follows the cursor without a jump.
void App::Impl::beginWindowMove() {
    if (draggingWindow_ || !window_) return;
    const PlatformCapabilities current =
        platform_ ? platform_->capabilities() : PlatformCapabilities{};
    if (current.compositorMove) {
        if (!platform_ || !platform_->startWindowMove(window_)) {
            logDebug("window move: compositor request unavailable");
            input_.cancelWindowMove();
            return;
        }
        logDebug("window move: compositor xdg_toplevel.move");
        // The compositor owns the drag from here and some compositors end it
        // without a pointer-up. Drop the move claim now so motion/hover routes
        // normally without an extra click; the strip press stays swallowed
        // until its release so a late mouse-up still cannot reach the shell.
        input_.cancelWindowMove();
        clearTabBarHover();
        dirty_ = true;
        return;
    }
    if (!current.nativePlacement) {
        // The compositor move seat vanished (or was never there) between the
        // press and the threshold crossing: never fall back to application
        // positioning on Wayland.
        logDebug("window move: no platform move path");
        input_.cancelWindowMove();
        return;
    }
    float gx = 0.0f;
    float gy = 0.0f;
    const SDL_MouseButtonFlags buttons = SDL_GetGlobalMouseState(&gx, &gy);
    if (SDL_getenv("POPTERM_DEBUG_TABS")) {
        int wx = 0;
        int wy = 0;
        SDL_GetWindowPosition(window_, &wx, &wy);
        logInfo("window move: buttons={} mouse={:.0f},{:.0f} window={},{}",
                static_cast<unsigned>(buttons), gx, gy, wx, wy);
    }
    if ((buttons & SDL_BUTTON_LMASK) == 0 ||
        !SDL_GetWindowPosition(window_, &dragAnchor_.windowX,
                               &dragAnchor_.windowY)) {
        // The press crossed the threshold but the drag cannot start (the
        // button was released during the event wait, or the window vanished).
        // The router already claimed the pointer for the move; drop that claim
        // or every later motion would be swallowed with nothing moving the
        // window. The press itself stays swallowed until its release.
        input_.cancelWindowMove();
        return;
    }
    dragAnchor_.mouseX = gx;
    dragAnchor_.mouseY = gy;
    draggingWindow_ = true;
    clearTabBarHover();
    dirty_ = true;
}

// Applies one sample of the tab-bar drag. The window must follow the pointer
// even when motion events stop arriving while it is being moved under the
// cursor (a fast fling does this), so the loop samples the global pointer
// every turn; a motion event only adds an earlier update. The settings panel
// drags its window the same way, which is why it never freezes.
void App::Impl::tickWindowMove() {
    if (!draggingWindow_) return;
    float gx = 0.0f;
    float gy = 0.0f;
    const SDL_MouseButtonFlags buttons = SDL_GetGlobalMouseState(&gx, &gy);
    if ((buttons & SDL_BUTTON_LMASK) == 0) {
        // The release can be lost when the window moves under the pointer (or
        // the compositor drops the grab). End the drag rather than staying
        // stuck and swallowing the next click. The router keeps the strip
        // press swallowed until its release, so a late mouse-up still cannot
        // reach the shell.
        draggingWindow_ = false;
        input_.cancelWindowMove();
        dirty_ = true;
        return;
    }
    const int nx = dragAnchor_.windowX +
                   static_cast<int>(std::lround(gx - dragAnchor_.mouseX));
    const int ny = dragAnchor_.windowY +
                   static_cast<int>(std::lround(gy - dragAnchor_.mouseY));
    wc_.moveTo(nx, ny);
}

void App::Impl::cancelWindowMove() {
    pendingWindowMove_ = false;
    draggingWindow_ = false;
    // The router keeps the press until release; focus loss, a hide or settings
    // opening must not leave an armed tab click behind for the next event.
    input_.clearTabBarPress();
}

void App::Impl::toggleWindowZoom() {
    if (!window_) return;
    const bool zoomed = wc_.toggleZoom();
    // Apply the new size to the grid in the same turn: waiting for the queued
    // SDL resize event would draw one frame with the old layout scaled to the
    // new window. On platforms where the size change lands later, the resize
    // event still runs the same path.
    int w = 0;
    int h = 0;
    if (SDL_GetWindowSize(window_, &w, &h) && w > 0 && h > 0) {
        updateLogicalPresentation(w, h);
        computeGrid(w, h);
        resizePanes();
    }
    // The frame and every pane rect moved under the pointer; the same stale
    // state a user resize clears must not survive.
    clearSelection();
    closeContextMenu();
    clearTabBarHover();
    clearHoverLink();
    resetClickState();
    input_.clearTabBarPress();
    textInput_.invalidateArea();
    dirty_ = true;
    logInfo("window zoom {}", zoomed ? "on" : "off");
}

void App::Impl::showWindow(std::string_view activationToken) {
    if (!ensureTab()) {
        // No shell could be created: stay hidden rather than presenting an
        // empty window. The hotkey/IPC command can retry.
        logError("no terminal session available; popup stays hidden");
        pendingPopupActivationToken_.clear();
        wc_.cancelPendingShow();
        return;
    }

    // A visible popup that lost focus is behind another app under the default
    // non-topmost stacking. Recall it instead of re-requesting a show, which
    // is a no-op while Visible. The settings window counts as app focus: the
    // popup is not "behind another app" while the user edits settings.
    if (wc_.isVisible() && !appFocused()) {
        logDebug("window: show requested; recalling unfocused popup");
        recallWindow(activationToken);
        return;
    }

    // A popup that opens empty and fills in a moment later looks broken. The
    // controller waits for the shell's first output, capped so a silent
    // command cannot keep the window hidden forever.
    const TerminalSession* tab = activeSession();
    if (!tab) {
        pendingPopupActivationToken_.clear();
        wc_.cancelPendingShow();
        return;
    }
    logDebug("window: show requested (contentReady={})", tab->gotOutput());
    // The window may map only after the prompt arrives; keep the compositor
    // token for the activation request when the show settles.
    pendingPopupActivationToken_.assign(activationToken);
    wc_.requestShow(tab->gotOutput());
}

void App::Impl::toggleWindow(std::string_view activationToken) {
    // The popup may outlive its last shell, so a summon from a hidden/hiding
    // window creates a fresh session first, exactly like showWindow().
    TerminalSession* tab = activeSession();
    if (!tab) {
        if (!ensureTab()) {
            logError("no terminal session available; popup stays hidden");
            pendingPopupActivationToken_.clear();
            wc_.cancelPendingShow();
            return;
        }
        tab = activeSession();
    }
    // Visible but unfocused means the popup sits behind another app (the
    // default non-topmost behavior): the hotkey recalls it. A focused window
    // — including focus held by its settings window — is already the user's
    // target, so the hotkey keeps its hide meaning.
    logDebug("window: toggle requested (visible={}, focused={}, "
             "contentReady={})",
             wc_.isVisible(), appFocused(), tab && tab->gotOutput());
    if (wc_.isVisible() && !appFocused()) {
        recallWindow(activationToken);
        return;
    }
    // The controller upgrades a queued prompt-show to an immediate show and
    // decides show vs hide from the state it just applied. A returning true
    // means it started the hide, so the same bookkeeping as hideWindow() runs
    // here: no settings window, search bar, hover link or live selection drag
    // may survive it.
    if (wc_.toggle(tab && tab->gotOutput())) {
        pendingPopupActivationToken_.clear();
        pendingSettingsActivationToken_.clear();
        closeSettings(false);
        clearWindowUiState();
    } else {
        pendingPopupActivationToken_.assign(activationToken);
    }
}

// The tray menu lives in the platform layer, but the actions it offers are
// application policy. Install them once the window, renderer and window
// controller exist; run() calls this after the first presented frame (or on
// the first idle turn of a hidden start), because nothing about the tray is
// needed to paint. cleanup() clears the actions again before the platform
// dies.
void App::Impl::setupTray() {
    ITray* tray = platform_ ? platform_->tray() : nullptr;
    if (!tray) return;

    TrayActions actions;
    actions.toggle = [this]() {
        noteShowRequest();
        toggleWindow();
    };
    actions.settings = [this]() {
        // Same sequence as the IPC `settings` command: bring the popup up as
        // the live preview behind the settings window, then open it.
        noteShowRequest();
        showWindow();
        openSettings();
    };
    actions.checkUpdate = [this]() {
        noteShowRequest();
        showWindow();
        openSettings({}, SettingsTab::Update);
    };
    actions.quit = [this]() { running_ = false; };

    tray->setActions(std::move(actions));
    tray->setTitle("popterm");
    tray->setTooltip(tr(uiLanguage_, "popterm - click to show or hide",
                        "popterm - 点击显示或隐藏"));
    updateTrayUpdateLabel();
    tray->setVisible(true);
    logInfo("tray: menu actions installed (Show/Hide, Settings, Check for "
            "Updates, Quit)");
}

void App::Impl::updateTrayUpdateLabel() {
    if (!platform_) return;
    ITray* tray = platform_->tray();
    if (!tray) return;
    const std::string version =
        updateService_ ? updateService_->knownLatestVersion() : std::string{};
    tray->setUpdateAvailable(version);
}

void App::Impl::noteShowRequest() {
    if (!benchEnabled_) return;
    // Only a hidden -> shown transition counts as a wake-up.
    if (wc_.isVisible() || wc_.isAnimating()) return;
    showRequestNs_ = steadyNs();
    benchShowFrameLogged_ = false;
}

void App::Impl::noteShellPrompt() {
    if (!benchEnabled_ || promptLogged_) return;
    promptLogged_ = true;
    logInfo("bench: shell prompt {:.1f} ms after start",
            static_cast<double>(steadyNs() - runStartNs_) / 1e6);
}

void App::Impl::handleCommand(std::string_view command,
                              std::string_view activationToken) {
    command = trimView(command);
    if (!command.empty()) logDebug("ipc: command '{}'", command);
    if (command == "toggle") {
        noteShowRequest();
        toggleWindow(activationToken);
    } else if (command == "show") {
        noteShowRequest();
        showWindow(activationToken);
    } else if (command == "hide") {
        hideWindow();
    } else if (command == "settings") {
        noteShowRequest();
        showWindow();
        openSettings(activationToken);
    } else if (command == "reload") {
        reloadConfig();
    } else if (command == "quit") {
        running_ = false;
    } else if (!command.empty()) {
        logWarn("ipc: unknown command '{}'",
                std::string(command).c_str());
    }
}

void App::Impl::reloadConfig() {
    const std::string path = configPath();
    Config next = loadConfigOrDefaults(path, "config reload");
    applyConfig(std::move(next));
    logInfo("config reloaded from {}", path.c_str());
}

std::vector<EventWake::WatchFd> App::Impl::loopWakeFds() const {
    std::vector<EventWake::WatchFd> fds;
    std::vector<SingleInstance::PollFd> ipc;
    single_.pollFds(&ipc);
    for (const SingleInstance::PollFd& pfd : ipc) {
        if (pfd.fd >= 0) fds.push_back({pfd.fd, pfd.read, pfd.write});
    }
    if (const int wake = io_.wakeFd(); wake >= 0) {
        fds.push_back({wake, true, false});
    }
    if (platform_) {
        for (const int fd : platform_->eventFds()) {
            if (fd >= 0) fds.push_back({fd, true, false});
        }
    }
    return fds;
}

Sint32 App::Impl::loopWaitTimeoutMs(uint64_t nowMs) const {
    constexpr uint64_t kInfinite = std::numeric_limits<uint64_t>::max();
    uint64_t wait = kInfinite;
    auto addRemaining = [&](uint64_t deadline) {
        const uint64_t remaining = deadline > nowMs ? deadline - nowMs : 0;
        wait = std::min(wait, remaining);
    };
    auto addRelative = [&](int64_t remaining) {
        if (remaining <= 0) {
            wait = 0;
            return;
        }
        wait = std::min(wait, static_cast<uint64_t>(remaining));
    };
    auto addFrame = [&] { wait = std::min<uint64_t>(wait, kFrameIntervalMs); };

    const bool onScreen = wc_.isVisible() || wc_.isAnimating();
    if (paceFrames_ && onScreen && (dirty_ || wc_.isAnimating())) {
        addRemaining(nextPresentMs_);
    }
    if (wc_.isAnimating() || settingsOpen_ || draggingWindow_ ||
        (attentionActive_ && onScreen) ||
        (railHoverAnim_.animating() && wc_.isVisible())) {
        addFrame();
    }
    if (attentionActive_ && !onScreen) {
        addRemaining(attentionStartMs_ + kAttentionDurationMs);
    }
    const TerminalSession* active = activeSession();
    if (wc_.isVisible() && focused_ && active &&
        active->engine().modes().cursorBlink) {
        addRemaining(blinkNextMs_);
    }
    if (selectionAutoscrollNextMs_ != 0) {
        addRemaining(selectionAutoscrollNextMs_);
    }
    if (resizeSnapDeadlineMs_) addRemaining(*resizeSnapDeadlineMs_);
    if (searchOpen_ && searchDirty_ && !searchQuery_.empty()) {
        addRemaining(searchRefreshEarliestMs_);
    }
    if (const std::optional<uint64_t> deadline = wc_.nextDeadlineMs()) {
        addRemaining(*deadline);
    }
    if (const std::optional<int64_t> ms = single_.nextTimeoutMs()) {
        addRelative(*ms);
    }
    if (platform_) {
        if (const std::optional<int64_t> ms =
                platform_->nextEventTimeoutMs()) {
            addRelative(*ms);
        }
    }
    if (updateService_) {
        if (const std::optional<std::int64_t> ms =
                updateService_->nextTimeoutMs()) {
            addRelative(*ms);
        }
    }
    bool pendingWrites = false;
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        for (const auto& [paneId, session] : tab->sessions) {
            (void)paneId;
            if (session->pty().hasPendingWrites()) {
                pendingWrites = true;
                break;
            }
        }
        if (pendingWrites) break;
    }
    if (pendingWrites) addFrame();

    if (wait == kInfinite) return -1;
    return static_cast<Sint32>(std::min<uint64_t>(
        wait, static_cast<uint64_t>(std::numeric_limits<Sint32>::max())));
}

// The Crt placeholder: the theme background with bright slices, then the white
// flash. The base fill is opaque at cover == 1, so the terminal cannot leak
// through before the dissolve; a configured opacity below 1 makes the whole
// layer translucent exactly like the settled window.
void App::Impl::paintCrtPlaceholder(int w, int h, const CrtFrame& crt) {
    const Rgb background = unpackRgb(cfg_.theme.resolve(cfg_.theme.defaultBg));
    const Rgb foreground = unpackRgb(cfg_.theme.resolve(cfg_.theme.defaultFg));
    const auto alpha = [](float a) {
        return static_cast<Uint8>(std::clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f);
    };
    const SDL_FRect full{0.0f, 0.0f, static_cast<float>(w),
                         static_cast<float>(h)};
    checkSdl(SDL_SetRenderDrawColor(sdlRenderer_, background.r, background.g,
                                    background.b, alpha(crt.cover)),
             warnedDrawColor_, "SDL_SetRenderDrawColor");
    checkSdl(SDL_RenderFillRect(sdlRenderer_, &full), warnedDrawColor_,
             "SDL_RenderFillRect");

    const Uint8 barAlpha = alpha(crt.cover * 0.45f);
    checkSdl(SDL_SetRenderDrawColor(sdlRenderer_, foreground.r, foreground.g,
                                    foreground.b, barAlpha),
             warnedDrawColor_, "SDL_SetRenderDrawColor");
    for (const CrtBand& band : crt.bands) {
        const Rect bar = crtBarRect(band, w, h);
        const SDL_FRect rect{static_cast<float>(bar.x),
                             static_cast<float>(bar.y),
                             static_cast<float>(bar.w),
                             static_cast<float>(bar.h)};
        checkSdl(SDL_RenderFillRect(sdlRenderer_, &rect), warnedDrawColor_,
                 "SDL_RenderFillRect");
    }

    if (crt.flash > 0.0f) {
        checkSdl(SDL_SetRenderDrawColor(sdlRenderer_, 255, 255, 255,
                                        alpha(crt.flash)),
                 warnedDrawColor_, "SDL_SetRenderDrawColor");
        checkSdl(SDL_RenderFillRect(sdlRenderer_, &full), warnedDrawColor_,
                 "SDL_RenderFillRect");
    }
}

void App::Impl::renderFrame() {
    syncLogicalPresentation();

    // Output may have arrived since the last query run while the search bar
    // is open. Refresh (throttled) before the match list is translated to
    // display rows below, so highlights never point at stale scrollback.
    refreshSearchForOutput();

    // Draw in the renderer's logical space (the grid-fitted content size), not
    // the window size: during the show/hide animation the window is mid-resize
    // or the frame is scaled in the renderer while the layout stays settled.
    int w = 0;
    int h = 0;
    if (!SDL_GetRenderLogicalPresentation(sdlRenderer_, &w, &h, nullptr) ||
        w <= 0 || h <= 0) {
        contentSize(&w, &h);
    }

    // Theme::resolve follows nested palette/default chains all the way down;
    // the local resolver this replaced stopped after a single palette hop and
    // so read a nested entry as a raw index.
    const Rgb background = unpackRgb(cfg_.theme.resolve(cfg_.theme.defaultBg));
    // A wipe clears to transparent so the unrevealed columns show the desktop;
    // the Crt picture does the same above and below its expanding band. Every
    // other frame clears to the theme background.
    const float reveal = std::clamp(presentationFrame_.reveal, 0.0f, 1.0f);
    const bool clipped = reveal < 1.0f;
    const CrtFrame& crt = presentationFrame_.crt;
    const bool crtActive = crt.active;
    // Where the toplevel is not resized per frame (Wayland and X11), the
    // scale-in runs in the renderer: the window stays at its resting rect and
    // the whole scene is drawn scaled around its centre over a transparent
    // buffer. This avoids compositor resize roundtrips and swapchain churn.
    bool contentScaled = false;
    float contentScaleX = 1.0f;
    float contentScaleY = 1.0f;
    if (!wc_.capabilities().windowResize && !clipped && !crtActive) {
        const Rect target = wc_.targetRect();
        if (target.w > 0 && target.h > 0 &&
            presentationFrame_.rect.w > 0 && presentationFrame_.rect.h > 0) {
            contentScaleX = std::clamp(
                static_cast<float>(presentationFrame_.rect.w) /
                    static_cast<float>(target.w),
                0.01f, 1.0f);
            contentScaleY = std::clamp(
                static_cast<float>(presentationFrame_.rect.h) /
                    static_cast<float>(target.h),
                0.01f, 1.0f);
            contentScaled =
                std::fabs(contentScaleX - 1.0f) > 1e-4f ||
                std::fabs(contentScaleY - 1.0f) > 1e-4f;
        }
    }
    if (clipped || crtActive || contentScaled) {
        checkSdl(SDL_SetRenderDrawColor(sdlRenderer_, 0, 0, 0, 0),
                 warnedDrawColor_, "SDL_SetRenderDrawColor");
    } else {
        checkSdl(SDL_SetRenderDrawColor(sdlRenderer_, background.r,
                                       background.g, background.b, 255),
                 warnedDrawColor_, "SDL_SetRenderDrawColor");
    }
    checkSdl(SDL_RenderClear(sdlRenderer_), warnedClear_, "SDL_RenderClear");
    checkSdl(SDL_SetRenderDrawBlendMode(sdlRenderer_, SDL_BLENDMODE_BLEND),
             warnedBlend_, "SDL_SetRenderDrawBlendMode");

    // Render-level animation styles. Wipe reveals the scene left to right; the
    // transparent clear above leaves the unrevealed part showing the desktop.
    if (clipped) {
        SDL_Rect clip{0, 0, static_cast<int>(w * reveal), h};
        checkSdl(SDL_SetRenderClipRect(sdlRenderer_, &clip), warnedClip_,
                 "SDL_SetRenderClipRect");
        // Paint the theme background only inside the revealed band.
        checkSdl(SDL_SetRenderDrawColor(sdlRenderer_, background.r,
                                       background.g, background.b, 255),
                 warnedDrawColor_, "SDL_SetRenderDrawColor");
        const SDL_FRect full{0.0f, 0.0f, static_cast<float>(w),
                             static_cast<float>(h)};
        checkSdl(SDL_RenderFillRect(sdlRenderer_, &full), warnedDrawColor_,
                 "SDL_RenderFillRect");
    }

    // Crt expands a vertical band from the centre line; the transparent clear
    // above leaves the rest of the window showing the desktop, so the popup
    // reads as a tube that has not lit up yet.
    if (crtActive) {
        const Rect band = crtTubeBand(crt.tube, w, h);
        const SDL_Rect clip{band.x, band.y, band.w, band.h};
        checkSdl(SDL_SetRenderClipRect(sdlRenderer_, &clip), warnedClip_,
                 "SDL_SetRenderClipRect");
    }

    // Scale-in without toplevel resizing: SDL scales both the render scale and
    // the viewport rect, so a centred viewport plus matching render scale
    // shrinks the complete scene around the window centre. Clear stayed
    // transparent outside the scaled rect; paint the theme background only
    // inside it.
    bool scaledViewportSet = false;
    if (contentScaled) {
        const Rect scaledVp = centeredScaleViewportRect(
            contentScaleX, contentScaleY, w, h);
        const SDL_Rect viewport{scaledVp.x, scaledVp.y, scaledVp.w, scaledVp.h};
        if (SDL_SetRenderScale(sdlRenderer_, contentScaleX, contentScaleY) &&
            SDL_SetRenderViewport(sdlRenderer_, &viewport)) {
            scaledViewportSet = true;
        } else {
            if (!warnedRenderScale_) {
                warnedRenderScale_ = true;
                logWarn("renderer scale viewport failed: {}", SDL_GetError());
            }
            (void)SDL_SetRenderScale(sdlRenderer_, 1.0f, 1.0f);
            (void)SDL_SetRenderViewport(sdlRenderer_, nullptr);
        }
        checkSdl(SDL_SetRenderDrawColor(sdlRenderer_, background.r,
                                       background.g, background.b, 255),
                 warnedDrawColor_, "SDL_SetRenderDrawColor");
        const SDL_FRect full{0.0f, 0.0f, static_cast<float>(w),
                             static_cast<float>(h)};
        checkSdl(SDL_RenderFillRect(sdlRenderer_, &full), warnedDrawColor_,
                 "SDL_RenderFillRect");
    }

    // Slide is a renderer-level content move: the window is already at its
    // target, so shifting the viewport slides the whole scene in from the
    // placement's edge without AppKit clamping it.
    const bool sliding = presentationFrame_.slideX != 0.0f ||
                         presentationFrame_.slideY != 0.0f;
    bool viewportShifted = false;
    if (sliding) {
        // Slide runs in the renderer's logical space (the fixed grid-fitted
        // content size). Using output pixels here would double the offset and
        // viewport at 2x and make the speed scale with the display.
        const Rect shiftedRect = slideViewportRect(
            presentationFrame_.slideX, presentationFrame_.slideY, w, h);
        const SDL_Rect shifted{shiftedRect.x, shiftedRect.y, shiftedRect.w,
                               shiftedRect.h};
        if (SDL_SetRenderViewport(sdlRenderer_, &shifted)) {
            viewportShifted = true;
        } else if (!warnedViewport_) {
            warnedViewport_ = true;
            logWarn("SDL_SetRenderViewport failed: {}", SDL_GetError());
        }
    }

    // The last tab may be gone while the window is still animating out: draw
    // the background first instead of returning before it.
    TerminalSession* active = activeSession();
    VTermEngine* term = active ? &active->engine() : nullptr;

    // A frame whose content is fully transparent, clipped away, slid off the
    // logical window or covered by the opaque background/placeholder only
    // needs the base background: skip building the pane list and every chrome
    // overlay, so the first animation frame does not scan the terminal grid.
    if (term && !presentationContentVisible(presentationFrame_)) {
        FrameScene hiddenScene;
        hiddenScene.windowW = w;
        hiddenScene.windowH = h;
        hiddenScene.contentHidden = true;
        renderer_.draw(hiddenScene);
    } else if (term) {
        // Selection is stored in absolute rows; clip it to this frame's
        // viewport once and hand the painter display coordinates. A selection
        // that spans several screens paints only its visible part.
        const std::optional<SelRange> selRange = displaySelection();

        PreeditOverlay& preeditOverlay = preeditScratch_;
        preeditOverlay.text.clear();
        preeditOverlay.x = 0;
        preeditOverlay.y = 0;
        const PreeditOverlay* preedit = nullptr;
        if (textInput_.preeditActive() && !textInput_.preedit().empty()) {
            const CursorState cur = term->cursor();
            if (cur.visible) {
                preeditOverlay.text.assign(textInput_.preedit());
                preeditOverlay.x = cur.x;
                preeditOverlay.y = cur.y;
                preedit = &preeditOverlay;
            }
        }

        MenuOverlay& menuOverlay = menuScratch_;
        const MenuOverlay* menu = nullptr;
        if (input_.menuOpen()) {
            // Fit the panel to the current labels/font before drawing; the
            // router owns the rectangle and the hovered row. Labels and
            // enablement come from the same state menuMetrics() used, so the
            // painted rows match what the router will accept.
            input_.layoutContextMenu(menuMetrics());
            const MenuGeometry geometry = input_.menuGeometry();
            menuOverlay.x = geometry.x;
            menuOverlay.y = geometry.y;
            menuOverlay.w = geometry.w;
            menuOverlay.h = geometry.h;
            menuOverlay.itemHeight = geometry.itemHeight;
            menuOverlay.hovered = input_.menuHover();
            const MenuState state = menuState();
            for (size_t i = 0; i < menuOverlay.labels.size(); ++i) {
                menuOverlay.labels[i] = state.labels[i];
            }
            for (size_t i = 0; i < menuOverlay.enabled.size(); ++i) {
                menuOverlay.enabled[i] = menuItemEnabled(
                    state.enabledMask, static_cast<int>(i));
            }
            menu = &menuOverlay;
        }

        TabBarOverlay& tabBar = tabBarScratch_;
        buildTabBar(w, tabBar);

        // Search layer: the bar is only shown while the field is open. Match
        // rows are absolute and translated here, once per frame, so the
        // painter only sees display coordinates.
        SearchOverlay& searchOverlay = searchScratch_;
        const SearchOverlay* search = nullptr;
        searchHighlightsScratch_.clear();
        if (searchOpen_) {
            searchOverlay.rect = focusedGeometry().searchBarRect(kSearchBarCells);
            searchOverlay.query.assign(searchQuery_);
            searchOverlay.hint.assign(tr(uiLanguage_, "Search", "搜索"));
            searchOverlay.current = searchCurrent_;
            searchOverlay.total =
                static_cast<int>(searchMatches_.size());
            searchOverlay.focused = focused_;
            search = &searchOverlay;
            buildSearchHighlights(searchHighlightsScratch_);
        }

        // Hover decoration. The row is a display row and every path that moves
        // the viewport clears it; the range check is a final guard for a frame
        // racing a resize.
        LinkHighlight& linkOverlay = linkScratch_;
        linkOverlay = LinkHighlight{};
        const LinkHighlight* link = nullptr;
        Tab* linkTab = activeTabModel();
        const TerminalSession* linkSession =
            (hoverLinkPane_ != 0 && linkTab)
                ? linkTab->session(hoverLinkPane_)
                : nullptr;
        if (hoverLink_ && linkSession && hoverLinkRow_ >= 0 &&
            hoverLinkRow_ < linkSession->engine().rows()) {
            linkOverlay.row = hoverLinkRow_;
            linkOverlay.startCol = hoverLink_->startCol;
            linkOverlay.endCol = hoverLink_->endCol;
            link = &linkOverlay;
        }

        // Scrollbar overlay. It is drawn last over the grid and the search
        // panel, and hidden while the window animates or the alternate screen
        // has no scrollback view.
        ScrollbarOverlay& scrollbarOverlay = scrollbarScratch_;
        scrollbarOverlay = ScrollbarOverlay{};
        const ScrollbarOverlay* scrollbar = nullptr;
        if (!term->modes().altScreen && term->historyLines() > 0 &&
            !wc_.isAnimating()) {
            const ScrollbarMetrics metrics = computeScrollbar(
                focusedGeometry().scrollbarRect(), term->rows(), term->historyLines(),
                term->scrollOffset());
            if (metrics.visible()) {
                scrollbarOverlay.track = metrics.track;
                scrollbarOverlay.thumb = metrics.thumb;
                scrollbarOverlay.hovered = input_.scrollbarHovered();
                scrollbarOverlay.dragging = input_.scrollbarDragging();
                scrollbar = &scrollbarOverlay;
            }
        }

        // Marker rail overlay: the fixed-pitch command ladder beside the
        // scrollbar, built from the active session's OSC 133 marks through
        // the same buildMarkerRail() the pointer events hit-test. The marks
        // span is valid only until the next engine mutation, so it is
        // consumed into reusable scratch storage immediately. The router stores
        // the hovered command's full-list index; resolve it to the visible
        // row so the painter can highlight it.
        MarkerRailOverlay& railOverlay = railScratch_;
        buildMarkerRail(railOverlay);
        const MarkerRailOverlay* markerRail = nullptr;
        if (railOverlay.visible()) {
            const int hoveredCommand = input_.railHoveredCommand();
            railOverlay.hoveredDash = -1;
            for (std::size_t i = 0; i < railOverlay.dashes.size(); ++i) {
                RailDash& dash = railOverlay.dashes[i];
                if (dash.index == hoveredCommand) {
                    railOverlay.hoveredDash = static_cast<int>(i);
                }
                dash.hoverT = railHoverAnim_.value(dash.index);
            }
            markerRail = &railOverlay;
        } else {
            railHoverAnim_.reset();
        }

        // Hover preview: derived from the same hovered index, so every path
        // that clears the rail hover (mouse leave, context menu, click-state
        // reset, a jump) clears the tooltip with it, and a new dash under
        // the pointer switches the content on the next frame.
        RailTooltip& railTooltipOverlay = railTooltipScratch_;
        const RailTooltip* railTooltip = nullptr;
        if (markerRail != nullptr) {
            buildRailTooltip(railOverlay, w, h, railTooltipOverlay);
            if (railTooltipOverlay.visible()) railTooltip = &railTooltipOverlay;
        }

        // One struct instead of a dozen positional arguments: the painters
        // read the same scene, so a new layer cannot shift another layer's
        // inputs. Each pane carries its own grid; the focused pane also owns
        // the selection, preedit, link and search highlights.
        std::vector<PaneScene>& panes = paneScratch_;
        panes.clear();
        const PaneBorderRects* focusBorder = nullptr;
        std::span<const PaneDivider> dividers;
        if (Tab* tab = activeTabModel()) {
            panes.reserve(tab->layout.panes.size());
            for (const PaneSlot& slot : tab->layout.panes) {
                TerminalSession* session = tab->session(slot.paneId);
                if (!session) continue;
                const bool paneFocused = slot.paneId == tab->focused;
                PaneScene pane;
                pane.screen = &session->engine();
                // Clip text/images to the grid; the right chrome lane stays
                // background so the scrollbar and rail never cover cells.
                pane.rect = slot.grid;
                pane.cols = slot.cols;
                pane.rows = slot.rows;
                pane.focused = paneFocused;
                pane.cursorVisible = cursorOn_;
                if (paneFocused) {
                    pane.selection = selRange ? &*selRange : nullptr;
                    pane.preedit = preedit;
                    pane.searchHighlights = std::span<const SearchHighlight>(
                        searchHighlightsScratch_);
                }
                // The hover link may belong to an unfocused pane.
                if (hoverLinkPane_ == slot.paneId) pane.link = link;
                // Placements are live-grid coordinates, so they are only shown
                // on the live view. While the user is scrolled into history
                // the images stay in the engine and reappear at the bottom.
                if (session->engine().scrollOffset() == 0) {
                    pane.graphics = session->engine().graphics();
                }
                panes.push_back(pane);
            }
            dividers = std::span<const PaneDivider>(tab->layout.dividers);
            if (tab->layout.panes.size() >= 2 && focused_) {
                if (const PaneSlot* slot = paneSlot(*tab, tab->focused)) {
                    focusBorderScratch_ = paneBorderRects(slot->rect);
                    focusBorder = &focusBorderScratch_;
                }
            }
        }

        FrameScene scene;
        scene.windowW = w;
        scene.windowH = h;
        if (auto scale = renderPixelScale()) {
            scene.pixelScaleX = scale->first;
            scene.pixelScaleY = scale->second;
        } else {
            scene.pixelScaleX = 0.0f;
            scene.pixelScaleY = 0.0f;
        }
        scene.focused = focused_;
        scene.panes = std::span<const PaneScene>(panes);
        scene.dividers = dividers;
        scene.hoveredDivider =
            dividerDragActive_ ? dividerDragSplitId_ : hoveredDividerSplitId_;
        scene.focusBorder = focusBorder;
        scene.menu = menu;
        scene.tabBar = tabBar.height > 0 ? &tabBar : nullptr;
        scene.search = search;
        scene.scrollbar = scrollbar;
        scene.markerRail = markerRail;
        scene.railTooltip = railTooltip;
        scene.attention = attentionStrength(SDL_GetTicks());
        renderer_.draw(scene);
    }

    // Restore the clip and viewport before the crt placeholder and the cover
    // layer: both cover the whole window and must not inherit the transition's
    // clip. An unrestored state would leak into the next frame. Crt is the
    // exception: its placeholder is painted below, so the clip lives until
    // then.
    if (clipped && !crtActive) {
        checkSdl(SDL_SetRenderClipRect(sdlRenderer_, nullptr), warnedClip_,
                 "SDL_SetRenderClipRect");
    }
    if (viewportShifted) {
        // No explicit viewport existed before the slide, so restoring means
        // clearing it back to the full logical presentation area.
        checkSdl(SDL_SetRenderViewport(sdlRenderer_, nullptr), warnedViewport_,
                 "SDL_SetRenderViewport");
    }

    if (crtActive) {
        paintCrtPlaceholder(w, h, crt);
        checkSdl(SDL_SetRenderClipRect(sdlRenderer_, nullptr), warnedClip_,
                 "SDL_SetRenderClipRect");
    }
    if (presentationFrame_.contentCover > 0.0f) {
        const float cover =
            std::clamp(presentationFrame_.contentCover, 0.0f, 1.0f);
        checkSdl(SDL_SetRenderDrawColor(
                     sdlRenderer_, background.r, background.g, background.b,
                     static_cast<Uint8>(cover * 255.0f + 0.5f)),
                 warnedDrawColor_, "SDL_SetRenderDrawColor");
        const SDL_FRect full{0.0f, 0.0f, static_cast<float>(w),
                             static_cast<float>(h)};
        checkSdl(SDL_RenderFillRect(sdlRenderer_, &full), warnedDrawColor_,
                 "SDL_RenderFillRect");
    }

    // The corner mask belongs to the scaled scene while the scaled viewport is
    // still active; the final opacity pass covers the whole window buffer, so
    // restore the plain logical state before it.
    const int frameRadius =
        nativeWindowChrome_ ? 0 : cfg_.window.cornerRadiusPx;
    (void)renderer_.applyWindowCorners(w, h, frameRadius);
    if (scaledViewportSet) {
        (void)SDL_SetRenderScale(sdlRenderer_, 1.0f, 1.0f);
        (void)SDL_SetRenderViewport(sdlRenderer_, nullptr);
    }

    // The window buffer is already transparent (SDL_WINDOW_TRANSPARENT), but
    // some compositors expose no per-window alpha protocol (GNOME Wayland
    // lacks wp_alpha_modifier_v1), and Linux has no native window chrome. Run
    // the final in-place blend pass so the configured opacity still takes
    // effect there. Crt uses the same plan: its placeholder layers stay raw
    // and this pass applies opacity once to the composited frame, so the
    // terminal never leaks through and settling does not jump.
    const WindowOpacityPlan opacityPlan = windowOpacityPlan(
        wc_.capabilities().windowAlpha, presentationFrame_.opacity);
    const float frameOpacity =
        opacityPlan.rendererPass ? opacityPlan.opacity : 1.0f;
    (void)renderer_.applyWindowOpacity(w, h, frameOpacity);

    // Clear the repaint request before presenting. Work queued in the rest of
    // this turn may set dirty_ again (a live settings apply re-renders the
    // terminal). Clearing it at the end of the frame would discard that
    // request and leave the old frame on screen whenever no blink timer forces
    // a redraw.
    dirty_ = false;
    checkSdl(SDL_RenderPresent(sdlRenderer_), warnedPresent_,
             "SDL_RenderPresent");
    if (paceFrames_) nextPresentMs_ = SDL_GetTicks() + kFrameIntervalMs;
    renderedFirstFrame_ = true;

    if (benchEnabled_) {
        const int64_t now = steadyNs();
        if (!benchFirstFrameLogged_) {
            benchFirstFrameLogged_ = true;
            logInfo("bench: first frame after {:.1f} ms",
                    static_cast<double>(now - runStartNs_) / 1e6);
            // Process entry -> first frame. Shown separately so the pre-run
            // part (loader, argument parsing, child-reaper startup) is visible
            // instead of only implied.
            if (const int64_t processStart = benchProcessStartNs();
                processStart != 0) {
                logInfo("bench: process -> run {:.1f} ms",
                        static_cast<double>(runStartNs_ - processStart) / 1e6);
                logInfo("bench: process -> first frame {:.1f} ms",
                        static_cast<double>(now - processStart) / 1e6);
            }
        }
        if (showRequestNs_ != 0 && !benchShowFrameLogged_) {
            benchShowFrameLogged_ = true;
            logInfo("bench: show -> first frame {:.2f} ms",
                    static_cast<double>(now - showRequestNs_) / 1e6);
        }
    }

    // Every pane was painted; clear each engine's damage, not just the
    // focused one.
    if (const Tab* tab = activeTabModel()) {
        for (const auto& [paneId, session] : tab->sessions) {
            session->engine().clearDamage();
        }
    }
}

void App::Impl::renderSettingsFrame() {
    if (!settingsOpen_) return;
    SettingsWindow::FrameResult result =
        settings_.frame(&settingsDraft_, configPath());

    if (result.updateAction != UpdateAction::None && updateService_) {
        switch (result.updateAction) {
            case UpdateAction::Check:
                updateService_->checkNow();
                break;
            case UpdateAction::OpenPage:
                (void)updateService_->openPage();
                break;
            case UpdateAction::DownloadInstall:
                updateService_->downloadAndInstall();
                break;
            case UpdateAction::None:
                break;
        }
    }
    if (result.shellIntegrationAction == ShellIntegrationAction::Install) {
        runShellIntegrationInstall();
    }

    // Apply after presenting so the frame the user clicked stays intact even
    // when applying changes the font atlas or window geometry. A failed apply
    // keeps the window open so its error stays visible.
    if (result.changed && settingsOpen_) {
        if (!applySettings()) result.close = false;
    }
    if (result.close) {
        // A text field that was still focused when Close/Esc arrived has
        // already been merged into the draft by writeBack(), but ImGui only
        // reports its deactivation on the next frame, which the panel will
        // not see. Flush it here so closing never drops a typed edit.
        if (settingsOpen_ &&
            !settingsDraft_.diff(settingsSnapshot_).empty() &&
            !applySettings()) {
            logWarn("settings: uncommitted edit discarded on close");
        }
        closeSettings();
    }
}

App::App() : impl_(std::make_unique<Impl>()) {}

App::~App() = default;

int App::run(std::string_view initialCommand,
             std::string_view activationToken) {
    return impl_->run(initialCommand, activationToken);
}

}  // namespace pt
