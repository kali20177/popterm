#include "app/App.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/AppInput.h"
#include "app/Config.h"
#include "app/SingleInstance.h"
#include "app/WindowController.h"
#include "core/Hotkey.h"
#include "core/Locale.h"
#include "core/Log.h"
#include "platform/IPlatform.h"
#include "render/Renderer.h"
#include "term/ChildReaper.h"
#include "term/IoThread.h"
#include "term/Pty.h"
#include "term/VTermEngine.h"
#include "ui/SettingsWindow.h"
#include "ui/TabBar.h"

namespace pt {
namespace {

// How long a requested show waits for the shell's first output before opening
// the popup anyway.
constexpr uint64_t kPromptWaitMs = 1200;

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

// Theme colours can be palette indices, truecolor, or the two "default"
// sentinels; renderer/clear needs concrete bytes.
Rgb resolveColor(Color c, const Theme& theme) {
    switch (c.kind()) {
        case Color::kPalette: {
            const Color entry = theme.palette[c.index() & 0xFFu];
            return unpackRgb(entry.rgbValue());
        }
        case Color::kRgb:
            return unpackRgb(c.rgbValue());
        case Color::kDefaultFg:
            return unpackRgb(theme.defaultFg.rgbValue());
        case Color::kDefaultBg:
            return unpackRgb(theme.defaultBg.rgbValue());
    }
    return Rgb{};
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

#if defined(__APPLE__)
constexpr const char* kDefaultCopyKey = "super+c";
constexpr const char* kDefaultPasteKey = "super+v";
constexpr const char* kDefaultSettingsKey = "super+comma";
constexpr const char* kDefaultNewTabKey = "super+t";
constexpr const char* kDefaultCloseTabKey = "super+w";
#else
constexpr const char* kDefaultCopyKey = "ctrl+shift+c";
constexpr const char* kDefaultPasteKey = "ctrl+shift+v";
constexpr const char* kDefaultSettingsKey = "ctrl+comma";
constexpr const char* kDefaultNewTabKey = "ctrl+shift+t";
constexpr const char* kDefaultCloseTabKey = "ctrl+shift+w";
#endif
constexpr const char* kDefaultNextTabKey = "ctrl+tab";
constexpr const char* kDefaultPrevTabKey = "ctrl+shift+tab";

}  // namespace

// One terminal session: its own PTY, screen engine and shell process.
struct Tab {
    int id = 0;          // IoThread session id (also the tab's identity)
    int number = 1;      // stable "Shell N" fallback label
    Pty pty;
    std::unique_ptr<VTermEngine> engine;
    std::string title;   // last OSC 0/2 title, empty until the shell sets one
    bool gotOutput = false;
};

struct App::Impl {
    struct Bindings {
        HotkeySpec scrollUp;
        HotkeySpec scrollDown;
        HotkeySpec pageUp;
        HotkeySpec pageDown;
        HotkeySpec scrollTop;
        HotkeySpec scrollBottom;
        HotkeySpec copy;
        HotkeySpec paste;
        HotkeySpec settings;
        HotkeySpec newTab;
        HotkeySpec closeTab;
        HotkeySpec nextTab;
        HotkeySpec prevTab;
    };

    Config cfg_{};
    SDL_Window* window_ = nullptr;
    SDL_Renderer* sdlRenderer_ = nullptr;
    // Device pixels per window point; glyphs are rasterised at this density so
    // a HiDPI output samples the atlas 1:1 instead of upscaling 1x bitmaps.
    float pixelDensity_ = 1.0f;
    bool pendingShow_ = false;
    uint64_t pendingShowDeadlineMs_ = 0;
    Renderer renderer_;
    IoThread io_;
    WindowController wc_;
    std::unique_ptr<Platform> platform_{};
    SingleInstance single_{};

    // Terminal sessions. The active one owns the visible grid, focus and IME.
    std::vector<std::unique_ptr<Tab>> tabs_;
    size_t active_ = 0;
    int nextTabId_ = 1;
    int nextShellNumber_ = 1;

    bool sdlInitialized_ = false;
    bool rendererReady_ = false;
    bool ioStarted_ = false;
    bool running_ = false;
    bool dirty_ = true;
    bool focused_ = false;
    int cols_ = 80;
    int rows_ = 24;

    // Selection, in display coordinates (inclusive).
    bool selActive_ = false;
    bool selDragging_ = false;
    int selAnchorX_ = 0;
    int selAnchorY_ = 0;
    int selEndX_ = 0;
    int selEndY_ = 0;
    int clickCount_ = 0;
    int lastClickX_ = -1;
    int lastClickY_ = -1;
    uint64_t lastClickMs_ = 0;

    // Cursor blink phase.
    bool cursorOn_ = true;
    uint64_t blinkNextMs_ = 0;

    std::string windowTitle_ = "popterm";
    // Resolved once per config apply; auto-detection on macOS allocates a
    // CFLocale, so it must not run per frame/per tab.
    UiLanguage uiLanguage_ = UiLanguage::English;

    Bindings bindings_{};

    // Settings panel (Dear ImGui, lazily initialised on first open).
    SettingsWindow settings_;
    bool settingsOpen_ = false;
    Config settingsSnapshot_{};
    Config settingsDraft_{};

    // IME composition. The preedit is drawn at the cursor and only the
    // committed SDL_EVENT_TEXT_INPUT reaches the PTY.
    std::string preedit_;
    bool preeditActive_ = false;
    // Last SDL_SetTextInputArea() rect, in window points. -1 = unset.
    int inputAreaX_ = -1;
    int inputAreaY_ = -1;
    int inputAreaW_ = -1;
    int inputAreaH_ = -1;

    // Inline context menu (window points).
    bool menuOpen_ = false;
    int menuX_ = 0;
    int menuY_ = 0;
    int menuW_ = 0;
    int menuH_ = 0;
    int menuItemH_ = 0;
    int menuHover_ = -1;
    bool menuClickConsumed_ = false;

    // Focus-loss hide delay (0 = hide immediately).
    uint64_t hideDeadlineMs_ = 0;

    // Tab bar hover state (ids, 0 = none) and the press-swallow flag so the
    // release of a bar click never reaches the shell.
    int hoveredTabId_ = 0;
    int hoveredCloseId_ = 0;
    bool hoverPlus_ = false;
    bool hoverGear_ = false;
    bool tabBarPressConsumed_ = false;

    // POPTERM_BENCH=1 timing probes.
    bool benchEnabled_ = false;
    int64_t runStartNs_ = 0;
    int64_t showRequestNs_ = 0;
    bool benchFirstFrameLogged_ = false;
    bool benchShowFrameLogged_ = false;
    bool promptLogged_ = false;

    // Failures that would otherwise repeat every frame.
    bool warnedVsync_ = false;
    bool warnedClear_ = false;
    bool warnedBlend_ = false;
    bool warnedPresent_ = false;
    bool warnedDrawColor_ = false;
    bool warnedTextInput_ = false;

    ~Impl() { cleanup(); }

    int run(std::string_view initialCommand);

    void cleanup();
    void checkSdl(bool ok, bool& warned, const char* what);
    void computeGrid(int windowW, int windowH);
    void contentSize(int* outW, int* outH) const;
    FontSpec displayFont() const;
    bool updatePixelDensity();
    void refreshPixelDensity();

    // Tabs -------------------------------------------------------------------
    Tab* activeTab();
    const Tab* activeTab() const;
    VTermEngine& engine();
    Tab* tabById(int id);
    int tabIndexById(int id) const;
    std::unique_ptr<Tab> spawnTabProcess(int cols, int rows);
    bool initTabEngine(Tab& tab);
    void addTab();
    void closeTab(size_t index);
    void activateTab(size_t index);
    bool ensureTab();
    void hideWindow();
    void resetClickState();
    void resizeTabs();
    int frameWidth() const;
    int tabBarHeight() const;
    TabBarOverlay buildTabBar(int windowWidth) const;
    void clearTabBarHover();
    void updateTabBarHover(float x, float y);
    bool handleTabBarButton(const SDL_Event& event);

    void showWindow();
    void toggleWindow();
    void updateLogicalPresentation(int windowW, int windowH);
    void syncLogicalPresentation();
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
    void openContextMenu(float x, float y);
    void closeContextMenu();
    void refreshContextMenuLayout();
    int menuItemAt(float x, float y) const;
    void noteShowRequest();
    void loadBindings();
    void applyWindowChrome();
    void openSettings();
    void closeSettings();
    void applySettings();
    void applyConfig(Config next);
    std::string configPath() const;
    void handleCommand(std::string_view command);
    void reloadConfig();
    void selectAt(int x, int y, int clicks);
    void clearSelection();
    SelRange selection() const;
    bool hasSelection() const;
    void shiftSelection(int dy);
    void scrollByLines(int lines);
    void copySelection();
    void pasteClipboard();
    void resetCursorBlink();
    void syncTitle();
    int cellX(float windowX) const;
    int cellY(float windowY) const;
    void renderFrame();
};

int App::Impl::run(std::string_view initialCommand) {
    benchEnabled_ = SDL_getenv("POPTERM_BENCH") != nullptr;
    if (benchEnabled_) runStartNs_ = steadyNs();

    int64_t benchStageNs = runStartNs_;
    auto benchStage = [&](const char* name) {
        if (!benchEnabled_) return;
        const int64_t now = steadyNs();
        logInfo("bench: %-12s %.1f ms", name,
                static_cast<double>(now - benchStageNs) / 1e6);
        benchStageNs = now;
    };

    auto fail = [this]() -> int {
        cleanup();
        return 1;
    };

    std::string err;
    cfg_ = Config::load(Config::defaultPath(), &err);
    uiLanguage_ = resolveUiLanguage(cfg_.language);
    if (!err.empty()) {
        // Invalid entries fall back to their defaults; a broken file must never
        // keep the terminal from starting.
        logWarn("config: %s", err.c_str());
    }
    benchStage("config");
    loadBindings();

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
        std::unique_ptr<Tab> first = spawnTabProcess(100, 30);
        if (!first) return 1;
        tabs_.push_back(std::move(first));
        active_ = 0;
    }
    benchStage("pty");

#if defined(__APPLE__)
    // Menu-bar agent behaviour: no Dock icon, no app-switcher entry.
    SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
#endif
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        logError("SDL_Init failed: %s", SDL_GetError());
        return 1;
    }
    sdlInitialized_ = true;
    benchStage("sdl-init");

    window_ = SDL_CreateWindow("popterm", cfg_.window.widthPx,
                               cfg_.window.heightPx,
                               SDL_WINDOW_BORDERLESS | SDL_WINDOW_HIDDEN |
                                   SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window_) {
        logError("SDL_CreateWindow failed: %s", SDL_GetError());
        return fail();
    }
    if (!SDL_SetWindowAlwaysOnTop(window_, cfg_.window.alwaysOnTop)) {
        logWarn("SDL_SetWindowAlwaysOnTop failed: %s", SDL_GetError());
    }
    checkSdl(SDL_TextInputActive(window_) || SDL_StartTextInput(window_),
             warnedTextInput_, "SDL_StartTextInput");

    sdlRenderer_ = SDL_CreateRenderer(window_, nullptr);
    if (!sdlRenderer_) {
        logError("SDL_CreateRenderer failed: %s", SDL_GetError());
        return fail();
    }
    checkSdl(SDL_SetRenderVSync(sdlRenderer_, 1), warnedVsync_,
             "SDL_SetRenderVSync");
    updatePixelDensity();
    {
        int pointsW = 0;
        int pointsH = 0;
        int pixelsW = 0;
        int pixelsH = 0;
        SDL_GetWindowSize(window_, &pointsW, &pointsH);
        SDL_GetWindowSizeInPixels(window_, &pixelsW, &pixelsH);
        logInfo("display: raster density %.2fx (%dx%d points, %dx%d pixels)",
                static_cast<double>(pixelDensity_), pointsW, pointsH, pixelsW,
                pixelsH);
    }
    benchStage("window+gfx");

    err.clear();
    if (!renderer_.init(sdlRenderer_, displayFont(), cfg_.theme, &err)) {
        logError("renderer init failed: %s", err.c_str());
        return fail();
    }
    rendererReady_ = true;
    benchStage("font+atlas");

    int windowW = cfg_.window.widthPx;
    int windowH = cfg_.window.heightPx;
    if (!SDL_GetWindowSize(window_, &windowW, &windowH)) {
        logWarn("SDL_GetWindowSize failed: %s", SDL_GetError());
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

    err.clear();
    if (!tabs_.empty() && !initTabEngine(*tabs_[0])) return fail();
    benchStage("engine");

    err.clear();
    auto started = io_.start();
    if (!started) {
        logError("io thread failed to start: %s",
                 started.error().message.c_str());
        return fail();
    }
    ioStarted_ = true;
    if (!tabs_.empty()) {
        auto added = io_.addSession(tabs_[0]->id, tabs_[0]->pty.fd());
        if (!added) {
            logWarn("io session attach failed: %s",
                    added.error().message.c_str());
        }
    }

    platform_ = createPlatform();
    if (!platform_) {
        logError("platform layer unavailable");
        return fail();
    }

    if (!wc_.init(window_, cfg_.window)) {
        logError("window controller init failed");
        return fail();
    }
    wc_.setScreenBoundsProvider(platform_->activeScreenUsableBounds);

    wc_.setContentSize(contentW, contentH);
    applyWindowChrome();

    registerHotkey();

    err.clear();
    if (!single_.listen(SingleInstance::defaultPath(), &err)) {
        logWarn("single-instance channel unavailable (%s); "
                "`popterm --toggle` will not reach this instance",
                err.c_str());
    }
    benchStage("ipc+hotkey");

    wc_.onShown = [this]() {
        if (Tab* tab = activeTab(); tab && tab->engine) {
            tab->engine->markAllDirty();
        }
        resetCursorBlink();
        dirty_ = true;
        if (platform_ && platform_->activateApp) platform_->activateApp();
    };
    wc_.onHidden = [this]() {
        // A queued show must not fire its deadline after the window hid, and a
        // swallowed tab-bar press must not eat the next terminal mouse-up.
        pendingShow_ = false;
        tabBarPressConsumed_ = false;
        hideDeadlineMs_ = 0;
        clearPreedit();
        closeContextMenu();
        closeSettings();
        SDL_ClearComposition(window_);
    };

    if (initialCommand == "show" || initialCommand == "toggle" ||
        initialCommand == "settings") {
        noteShowRequest();
        showWindow();
    }
    if (initialCommand == "settings") openSettings();

    // The shell is already running (M0 always prewarms): config.prewarm only
    // decides whether that would happen lazily on first show in later phases.

    running_ = true;
    while (running_) {
        // While the window is on screen, animating, or the settings panel is
        // open we want a 60 Hz tick; while hidden a slower wake-up is enough to
        // service the IPC socket.
        const bool active =
            wc_.isVisible() || wc_.isAnimating() || settingsOpen_;
        const Sint32 timeout = active ? 16 : 50;

        SDL_Event event;
        if (SDL_WaitEventTimeout(&event, timeout)) {
            do {
                handleEvent(event);
            } while (SDL_WaitEventTimeout(&event, 0));
        }

        single_.poll([this](std::string_view command) {
            handleCommand(command);
        });

        io_.pump(
            [this](int session, std::string_view data) {
                Tab* tab = tabById(session);
                if (!tab || !tab->engine) return;
                if (!tab->gotOutput) {
                    tab->gotOutput = true;
                    if (benchEnabled_ && !promptLogged_) {
                        promptLogged_ = true;
                        logInfo("bench: shell prompt %.1f ms after start",
                                static_cast<double>(steadyNs() - runStartNs_) /
                                    1e6);
                    }
                }
                tab->engine->feed(data);
                if (tab == activeTab()) dirty_ = true;
            },
            [this](int session, int status) {
                (void)status;  // the I/O thread only knows "hung up"
                const int index = tabIndexById(session);
                if (index < 0) return;  // already closed (e.g. by the user)
                // The child usually exited by the time its pty reports EOF;
                // report the real code when it can be reaped, otherwise say
                // "ended" instead of fabricating a status.
                const int exitCode = tabs_[index]->pty.tryReap();
                if (exitCode >= 0) {
                    logInfo("pty session %d ended (status %d)", session,
                            exitCode);
                } else {
                    logInfo("pty session %d ended", session);
                }
                if (tabs_.size() == 1 && cfg_.quitOnShellExit) {
                    logInfo("shell exited; quitting (app.quit_on_shell_exit)");
                    running_ = false;
                    return;
                }
                if (tabs_.size() == 1) {
                    // The popup has no shell left: close it like a terminal
                    // window and start a fresh one the next time it is
                    // summoned.
                    logInfo("shell exited; popup hidden (hotkey = new shell, "
                            "--quit = stop the resident process)");
                }
                closeTab(static_cast<size_t>(index));
            });

        bool rang = false;
        for (const std::unique_ptr<Tab>& tab : tabs_) {
            if (tab->engine && tab->engine->takeBellCount() > 0) rang = true;
        }
        if (rang) {
            switch (cfg_.bell) {
                case BellMode::Off:
                    break;
                case BellMode::Audible:
                    if (platform_ && platform_->beep) platform_->beep();
                    break;
                case BellMode::Visual:
                default:
                    // A focused window already has the user's attention.
                    if (!focused_) {
                        SDL_FlashWindow(window_, SDL_FLASH_BRIEFLY);
                    }
                    break;
            }
        }
        syncTitle();

        // Do not reap here: waitpid() consumes the status that the IoThread
        // hangup callback needs for its log line, and clearing pid_ would leave
        // terminate() unable to signal the process group. Exit events close
        // tabs; cleanup()/terminate() remain responsible for reaping.

        if (platform_ && platform_->pollEvents) platform_->pollEvents();

        const uint64_t nowMs = SDL_GetTicks();
        wc_.tick(nowMs);

        const Tab* activeTabPtr = activeTab();
        if (pendingShow_) {
            if (!activeTabPtr || !activeTabPtr->engine) {
                // The session vanished (or never initialised): the deadline
                // must not pop an empty window.
                pendingShow_ = false;
            } else if (activeTabPtr->gotOutput ||
                       nowMs >= pendingShowDeadlineMs_) {
                pendingShow_ = false;
                wc_.show();
            }
        }

        if (hideDeadlineMs_ != 0 && nowMs >= hideDeadlineMs_) {
            hideDeadlineMs_ = 0;
            closeSettings();
            hideWindow();
        }

        const bool onScreen = wc_.isVisible() || wc_.isAnimating();
        if (!settingsOpen_) updateTextInputArea();
        if (!settingsOpen_ && onScreen && wc_.isVisible() && focused_ &&
            activeTabPtr && activeTabPtr->engine &&
            activeTabPtr->engine->modes().cursorBlink) {
            if (nowMs >= blinkNextMs_) {
                cursorOn_ = !cursorOn_;
                blinkNextMs_ = nowMs + 500;
                dirty_ = true;
            }
        } else {
            cursorOn_ = true;
            blinkNextMs_ = nowMs + 500;
        }

        if (onScreen && (dirty_ || wc_.isAnimating() || settingsOpen_)) {
            renderFrame();
        }

        if (benchEnabled_ && showRequestNs_ != 0 &&
            wc_.visibility() == Visibility::Visible) {
            logInfo("bench: show -> fully visible %.1f ms",
                    static_cast<double>(steadyNs() - showRequestNs_) / 1e6);
            showRequestNs_ = 0;
        }
    }

    logInfo("popterm: shutting down");
    cleanup();
    return 0;
}

void App::Impl::cleanup() {
    // Tear the ImGui context down before the SDL window/renderer it borrows.
    settings_.shutdown();
    if (ioStarted_) {
        io_.stop();
        ioStarted_ = false;
    }
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        tab->pty.terminate();
        if (tab->engine) tab->engine->shutdown();
    }
    tabs_.clear();
    // Every tab shell was handed to the reaper above. stop() gives pending
    // SIGKILLs their grace (bounded), force-kills the rest and reaps them.
    // Children closed via Pty::close() are not tracked here, but the reaper's
    // waitpid(-1) still collects them once they exit.
    ChildReaper::instance().stop();
    active_ = 0;
    wc_.shutdown();
    if (rendererReady_) {
        renderer_.shutdown();
        rendererReady_ = false;
    }
    single_.close();
    platform_.reset();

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
    logWarn("%s failed: %s", what, SDL_GetError());
}

// ---------------------------------------------------------------------------
// Tabs
// ---------------------------------------------------------------------------

Tab* App::Impl::activeTab() {
    return active_ < tabs_.size() ? tabs_[active_].get() : nullptr;
}

const Tab* App::Impl::activeTab() const {
    return active_ < tabs_.size() ? tabs_[active_].get() : nullptr;
}

VTermEngine& App::Impl::engine() { return *tabs_[active_]->engine; }

Tab* App::Impl::tabById(int id) {
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        if (tab->id == id) return tab.get();
    }
    return nullptr;
}

int App::Impl::tabIndexById(int id) const {
    for (size_t i = 0; i < tabs_.size(); ++i) {
        if (tabs_[i]->id == id) return static_cast<int>(i);
    }
    return -1;
}

// Spawns a shell; the engine is attached once the renderer (and therefore the
// font metrics) exists. The first tab does this before SDL_Init so the shell
// can warm up while SDL and the window are created.
std::unique_ptr<Tab> App::Impl::spawnTabProcess(int cols, int rows) {
    auto tab = std::make_unique<Tab>();
    tab->id = nextTabId_++;
    tab->number = nextShellNumber_++;

    PtyOptions options;
    options.shell = cfg_.shell;
    options.cols = cols;
    options.rows = rows;

    auto spawned = tab->pty.spawn(options);
    if (!spawned) {
        logError("pty spawn failed: %s", spawned.error().message.c_str());
        return nullptr;
    }
    return tab;
}

bool App::Impl::initTabEngine(Tab& tab) {
    std::string err;
    tab.engine = std::make_unique<VTermEngine>();
    tab.engine->setCursorDefaults(cfg_.cursorShape, cfg_.cursorBlink);
    Tab* target = &tab;
    if (!tab.engine->init(
            cols_, rows_,
            [target](std::string_view bytes) { target->pty.write(bytes); },
            &err)) {
        logError("terminal engine init failed: %s", err.c_str());
        tab.engine.reset();
        return false;
    }
    tab.engine->setScrollbackLimit(
        static_cast<size_t>(std::max(0, cfg_.scrollbackBytes)));
    if (!tab.pty.resize(cols_, rows_)) {
        logWarn("pty resize to %dx%d failed", cols_, rows_);
    }
    if (ioStarted_) {
        auto added = io_.addSession(tab.id, tab.pty.fd());
        if (!added) {
            logWarn("io session attach failed: %s",
                    added.error().message.c_str());
        }
    }
    return true;
}

// New tab from a bar click or a shortcut: spawn, attach, switch to it.
void App::Impl::addTab() {
    std::unique_ptr<Tab> tab = spawnTabProcess(cols_, rows_);
    if (!tab) return;
    if (!initTabEngine(*tab)) {
        logError("terminal engine init failed; discarding the new shell");
        tab->pty.terminate();
        return;
    }

    Tab* previous = activeTab();
    if (focused_ && previous && previous->engine) {
        previous->engine->focusEvent(false);
    }
    tabs_.push_back(std::move(tab));
    active_ = tabs_.size() - 1;
    clearSelection();
    closeContextMenu();
    clearPreedit();
    clearTabBarHover();
    resetClickState();
    resetCursorBlink();
    if (focused_ && tabs_.back()->engine) tabs_.back()->engine->focusEvent(true);
    dirty_ = true;
    logInfo("tab %d created (shell %d)", tabs_[active_]->id,
            tabs_[active_]->number);
}

void App::Impl::closeTab(size_t index) {
    if (index >= tabs_.size()) return;
    const int id = tabs_[index]->id;
    const bool wasActive = index == active_;

    if (focused_ && wasActive) {
        Tab* closing = tabs_[index].get();
        if (closing->engine) closing->engine->focusEvent(false);
    }

    io_.removeSession(id);
    // Close the pty, hang up the shell (and its process group) and reap it:
    // erasing the tab must not leave a zombie behind.
    tabs_[index]->pty.terminate();
    if (tabs_[index]->engine) tabs_[index]->engine->shutdown();
    tabs_.erase(tabs_.begin() + static_cast<std::ptrdiff_t>(index));

    if (tabs_.empty()) {
        active_ = 0;
    } else if (index < active_) {
        --active_;
    } else if (index == active_) {
        active_ = std::min(active_, tabs_.size() - 1);
    }

    clearSelection();
    closeContextMenu();
    clearPreedit();
    clearTabBarHover();
    resetClickState();
    resetCursorBlink();
    tabBarPressConsumed_ = false;
    dirty_ = true;
    logInfo("tab %d closed (%zu remaining)", id, tabs_.size());

    if (tabs_.empty()) {
        // No shell left to show: never let a pending deadline pop the empty
        // window back up.
        pendingShow_ = false;
        closeSettings();
        windowTitle_ = "popterm";
        if (window_) SDL_SetWindowTitle(window_, "popterm");
        hideWindow();
    } else if (focused_ && wasActive) {
        Tab* current = activeTab();
        if (current && current->engine) current->engine->focusEvent(true);
    }
}

void App::Impl::activateTab(size_t index) {
    if (index >= tabs_.size() || index == active_) return;

    Tab* previous = activeTab();
    if (focused_ && previous && previous->engine) {
        previous->engine->focusEvent(false);
    }
    active_ = index;
    clearSelection();
    closeContextMenu();
    clearPreedit();
    clearTabBarHover();
    resetClickState();
    resetCursorBlink();
    // Force the IME candidate window to follow the new cursor next frame.
    inputAreaX_ = inputAreaY_ = inputAreaW_ = inputAreaH_ = -1;
    if (focused_) {
        Tab* current = activeTab();
        if (current && current->engine) current->engine->focusEvent(true);
    }
    dirty_ = true;
}

// The popup may outlive its last shell: create a fresh tab on the next summon.
bool App::Impl::ensureTab() {
    if (!tabs_.empty()) return true;
    std::unique_ptr<Tab> tab = spawnTabProcess(cols_, rows_);
    if (!tab) return false;
    if (!initTabEngine(*tab)) {
        logError("terminal engine init failed; discarding the lazy shell");
        tab->pty.terminate();
        return false;
    }
    tabs_.push_back(std::move(tab));
    active_ = 0;
    resetCursorBlink();
    dirty_ = true;
    logInfo("tab %d created (shell %d, lazy)", tabs_.front()->id,
            tabs_.front()->number);
    return true;
}

void App::Impl::hideWindow() {
    // A show queued for a prompt must not outlive the hide: its deadline could
    // otherwise reopen the popup after the user dismissed it.
    pendingShow_ = false;
    // Stale hover would make the next click look like it landed on a visible
    // close cross (and a stale double-click would select the wrong word).
    clearTabBarHover();
    resetClickState();
    wc_.hide();
}

void App::Impl::resetClickState() {
    clickCount_ = 0;
    lastClickX_ = -1;
    lastClickY_ = -1;
    lastClickMs_ = 0;
}

void App::Impl::resizeTabs() {
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        if (tab->engine) tab->engine->resize(cols_, rows_);
        if (!tab->pty.resize(cols_, rows_)) {
            logWarn("pty resize to %dx%d failed for tab %d", cols_, rows_,
                    tab->id);
        }
    }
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

TabBarOverlay App::Impl::buildTabBar(int windowWidth) const {
    TabBarOverlay bar;
    bar.height = tabBarHeight();
    if (bar.height <= 0) return bar;

    std::vector<TabInfo> infos;
    infos.reserve(tabs_.size());
    for (size_t i = 0; i < tabs_.size(); ++i) {
        const Tab& tab = *tabs_[i];
        TabInfo info;
        info.id = tab.id;
        info.title =
            tab.title.empty()
                ? std::string(tr(uiLanguage_, "Shell ", "终端 ")) +
                      std::to_string(tab.number)
                : tab.title;
        info.active = i == active_;
        infos.push_back(std::move(info));
    }
    return layoutTabBar(windowWidth, bar.height,
                        std::max(1, renderer_.cellWidth()),
                        std::max(1, renderer_.cellHeight()), infos,
                        hoveredTabId_, hoveredCloseId_, hoverPlus_,
                        hoverGear_);
}

void App::Impl::clearTabBarHover() {
    if (hoveredTabId_ != 0 || hoveredCloseId_ != 0 || hoverPlus_ ||
        hoverGear_) {
        hoveredTabId_ = 0;
        hoveredCloseId_ = 0;
        hoverPlus_ = false;
        hoverGear_ = false;
        dirty_ = true;
    }
}

void App::Impl::updateTabBarHover(float x, float y) {
    // During the show/hide animation the strip is drawn in the logical
    // coordinate space and scaled to the window, so raw window points do not
    // map onto it. No hover feedback (and no clickable targets) until settled.
    if (wc_.visibility() != Visibility::Visible || tabBarHeight() <= 0 ||
        y < 0.0f || y >= static_cast<float>(tabBarHeight())) {
        clearTabBarHover();
        return;
    }

    const TabBarOverlay bar = buildTabBar(frameWidth());
    const TabBarHitResult hit = hitTestTabBar(bar, x, y);

    int tabId = 0;
    int closeId = 0;
    bool plus = hit.kind == TabBarHit::Plus;
    bool gear = hit.kind == TabBarHit::Gear;
    if (hit.kind == TabBarHit::Tab) tabId = hit.tabId;
    if (hit.kind == TabBarHit::Close) {
        tabId = hit.tabId;
        closeId = hit.tabId;
    }
    if (tabId != hoveredTabId_ || closeId != hoveredCloseId_ ||
        plus != hoverPlus_ || gear != hoverGear_) {
        hoveredTabId_ = tabId;
        hoveredCloseId_ = closeId;
        hoverPlus_ = plus;
        hoverGear_ = gear;
        dirty_ = true;
    }
}

bool App::Impl::handleTabBarButton(const SDL_Event& event) {
    if (tabBarHeight() <= 0) {
        // No strip to own the release: a flag left by an earlier press must
        // not swallow the next terminal mouse-up.
        tabBarPressConsumed_ = false;
        return false;
    }
    const bool inBar =
        event.button.y >= 0.0f &&
        event.button.y < static_cast<float>(tabBarHeight());
    // During the show/hide animation drawing and hit-testing use different
    // coordinate spaces (logical vs. window points). Swallow bar-area input so
    // a click cannot type into the grid or mutate a tab, and never leave a
    // press flag behind.
    if (wc_.visibility() != Visibility::Visible) {
        if (event.button.down) return inBar;
        const bool swallow = tabBarPressConsumed_ || inBar;
        tabBarPressConsumed_ = false;
        return swallow;
    }
    if (event.button.down) {
        if (!inBar) {
            // A press outside the bar starts a terminal interaction; clear any
            // stale swallow left over from a press whose release was eaten
            // (e.g. by the settings panel).
            tabBarPressConsumed_ = false;
            return false;
        }
        tabBarPressConsumed_ = true;
        // Remember the hover state the user could see *before* the click: an
        // idle tab's cross only counts when it was already hovered, while the
        // active tab always paints its cross.
        const int closeIdBefore = hoveredCloseId_;
        updateTabBarHover(event.button.x, event.button.y);
        if (event.button.button != SDL_BUTTON_LEFT) return true;

        int windowW = 0;
        int height = 0;
        if (window_) SDL_GetWindowSize(window_, &windowW, &height);
        const TabBarOverlay bar = buildTabBar(frameWidth());
        const TabBarHitResult hit =
            hitTestTabBar(bar, event.button.x, event.button.y);
        if (SDL_getenv("POPTERM_DEBUG_TABS")) {
            logInfo("tabbar: window %d logical %d bar %d click %.1f,%.1f -> "
                    "hit %d (id %d), gear x=%d..%d plus x=%d..%d",
                    windowW, frameWidth(), tabBarHeight(), event.button.x,
                    event.button.y, static_cast<int>(hit.kind), hit.tabId,
                    bar.gearRect.x, bar.gearRect.x + bar.gearRect.w,
                    bar.plusRect.x, bar.plusRect.x + bar.plusRect.w);
        }
        switch (hit.kind) {
            case TabBarHit::Gear:
                openSettings();
                return true;
            case TabBarHit::Plus:
                addTab();
                return true;
            case TabBarHit::Close: {
                const int index = tabIndexById(hit.tabId);
                if (index < 0) return true;
                const int activeId =
                    active_ < tabs_.size() ? tabs_[active_]->id : 0;
                if (tabBarClickCloses(hit.tabId, closeIdBefore, activeId)) {
                    closeTab(static_cast<size_t>(index));
                } else {
                    // The cross was never painted (idle tab, no hover): the
                    // click means "switch to this tab".
                    activateTab(static_cast<size_t>(index));
                }
                return true;
            }
            case TabBarHit::Tab: {
                const int index = tabIndexById(hit.tabId);
                if (index >= 0) activateTab(static_cast<size_t>(index));
                return true;
            }
            case TabBarHit::None:
                return true;  // empty strip: swallow, never type into the shell
        }
        return true;
    }

    // Release: swallow the up that belongs to a bar press even if the pointer
    // has wandered off the bar in the meantime.
    if (tabBarPressConsumed_) {
        tabBarPressConsumed_ = false;
        return true;
    }
    return inBar;
}

void App::Impl::computeGrid(int windowW, int windowH) {
    const int cellW = std::max(1, renderer_.cellWidth());
    const int cellH = std::max(1, renderer_.cellHeight());
    const int padding = std::max(0, cfg_.paddingPx);
    const int bar = tabBarHeight();
    cols_ = std::max(2, (windowW - 2 * padding) / cellW);
    rows_ = std::max(2, (windowH - 2 * padding - bar) / cellH);
}

// Window size in points that the current grid needs. One source of truth:
// the window is resized to this and the logical presentation is set to it, so
// the two can never drift apart and force SDL to rescale the frame.
void App::Impl::contentSize(int* outW, int* outH) const {
    const int padding = std::max(0, cfg_.paddingPx);
    if (outW) {
        *outW = std::max(1, renderer_.widthForCols(cols_) + 2 * padding);
    }
    if (outH) {
        *outH = std::max(1, renderer_.heightForRows(rows_) + 2 * padding +
                               tabBarHeight());
    }
}

// The configured font size is in logical pixels; the raster scale follows the
// window's backing store so HiDPI output gets native-resolution glyphs.
FontSpec App::Impl::displayFont() const {
    FontSpec spec = cfg_.font;
    spec.rasterScale = pixelDensity_;
    return spec;
}

// Device pixels per window point. Measured from the window's actual backing
// store, not trusted from SDL_GetWindowPixelDensity() alone: the atlas has to
// match the pixels the renderer writes, and a ratio that is too small makes
// every glyph a tiny bitmap blown up over its cell (blocky text), while one
// that is too large only wastes memory. Clamped so a bogus ratio can never
// rasterise below 1x. Returns true when the value changed.
bool App::Impl::updatePixelDensity() {
    if (!window_) return false;

    float density = SDL_GetWindowPixelDensity(window_);
    int pointsW = 0;
    int pointsH = 0;
    int pixelsW = 0;
    int pixelsH = 0;
    if (SDL_GetWindowSize(window_, &pointsW, &pointsH) && pointsW > 0 &&
        pointsH > 0 && SDL_GetWindowSizeInPixels(window_, &pixelsW, &pixelsH) &&
        pixelsW > 0 && pixelsH > 0) {
        density = static_cast<float>(pixelsW) / static_cast<float>(pointsW);
    }
    if (!(density > 0.0f)) density = 1.0f;
    density = std::clamp(density, 1.0f, 4.0f);

    if (density == pixelDensity_) return false;
    pixelDensity_ = density;
    return true;
}

// A window dragged between displays with different backing scales changes its
// device pixel ratio: re-rasterise the atlas at the new density and re-fit the
// grid, since rounded cell metrics can shift by a pixel.
void App::Impl::refreshPixelDensity() {
    if (!window_) return;
    if (!updatePixelDensity()) return;

    int windowW = 0;
    int windowH = 0;
    SDL_GetWindowSize(window_, &windowW, &windowH);
    logInfo("display: raster density %.2fx (window %dx%d points)",
            static_cast<double>(pixelDensity_), windowW, windowH);

    std::string fontErr;
    if (!renderer_.setFont(displayFont(), &fontErr)) {
        logWarn("font reload after display change failed: %s",
                fontErr.c_str());
    }

    int w = 0;
    int h = 0;
    if (SDL_GetWindowSize(window_, &w, &h)) {
        computeGrid(w, h);
        resizeTabs();
        // Cell metrics may have changed: old selections and the menu position
        // no longer map to the same text.
        clearSelection();
        closeContextMenu();
        clearTabBarHover();
        resetClickState();
        inputAreaX_ = inputAreaY_ = inputAreaW_ = inputAreaH_ = -1;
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

// SDL renders in window points while fonts are measured in pixels. With
// HIGH_PIXEL_DENSITY on a Retina display that mismatch would draw the grid into
// a quarter of the window, so map the logical size onto the output and keep one
// coordinate space (window points) everywhere above this line.
void App::Impl::updateLogicalPresentation(int windowW, int windowH) {
    if (!sdlRenderer_ || windowW <= 0 || windowH <= 0) return;
    if (!SDL_SetRenderLogicalPresentation(sdlRenderer_, windowW, windowH,
                                          SDL_LOGICAL_PRESENTATION_LETTERBOX)) {
        logWarn("SDL_SetRenderLogicalPresentation failed: %s", SDL_GetError());
    }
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
    if (!platform_ || !platform_->hotkey) return;

    platform_->hotkey->unregister();

    HotkeySpec spec;
    std::string err;
    if (!parseHotkey(cfg_.hotkey, &spec, &err)) {
        logWarn("hotkey '%s' is invalid (%s); bind `popterm --toggle` in your "
                "desktop settings instead",
                cfg_.hotkey.c_str(), err.c_str());
        return;
    }
    if (!platform_->hotkey->registerHotkey(
            spec,
            [this]() {
                noteShowRequest();
                toggleWindow();
            },
            &err)) {
        // Wayland has no core global-hotkey protocol; this is expected there.
        logWarn("hotkey %s could not be registered (%s); bind `popterm "
                "--toggle` in your desktop settings",
                hotkeyToString(spec).c_str(), err.c_str());
        return;
    }
    logInfo("hotkey %s registered", hotkeyToString(spec).c_str());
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
        logWarn("SDL_GetWindowSize failed: %s", SDL_GetError());
        return;
    }
    // Drop stale events that were queued while the animation changed the size.
    if (eventW != w || eventH != h) return;

    updateLogicalPresentation(w, h);
    computeGrid(w, h);
    resizeTabs();
    // Cell coordinates from before the resize no longer mean anything, and
    // tab rects (including the close crosses) have moved.
    clearSelection();
    closeContextMenu();
    clearTabBarHover();
    resetClickState();
    tabBarPressConsumed_ = false;
    inputAreaX_ = inputAreaY_ = inputAreaW_ = inputAreaH_ = -1;
    int contentW = 0;
    int contentH = 0;
    contentSize(&contentW, &contentH);
    wc_.setContentSize(contentW, contentH);
    dirty_ = true;
}

int App::Impl::cellX(float windowX) const {
    const int cellW = std::max(1, renderer_.cellWidth());
    const int padding = std::max(0, cfg_.paddingPx);
    const int x = static_cast<int>(std::floor(windowX - padding)) / cellW;
    return std::clamp(x, 0, std::max(0, cols_ - 1));
}

int App::Impl::cellY(float windowY) const {
    const int cellH = std::max(1, renderer_.cellHeight());
    const int padding = std::max(0, cfg_.paddingPx);
    const int y = static_cast<int>(
                      std::floor(windowY - padding - tabBarHeight())) /
                  cellH;
    return std::clamp(y, 0, std::max(0, rows_ - 1));
}

SelRange App::Impl::selection() const {
    return normalizeSelection(selAnchorX_, selAnchorY_, selEndX_, selEndY_);
}

bool App::Impl::hasSelection() const {
    if (!selActive_) return false;
    const SelRange r = selection();
    if (r.startX != r.endX || r.startY != r.endY) return true;
    // A single-cell range is only meaningful when a double/triple click
    // produced it (word or line hit on a one-cell word).
    return clickCount_ >= 2;
}

void App::Impl::clearSelection() {
    if (!selActive_) return;
    selActive_ = false;
    selDragging_ = false;
    dirty_ = true;
}

void App::Impl::resetCursorBlink() {
    cursorOn_ = true;
    blinkNextMs_ = SDL_GetTicks() + 500;
}

void App::Impl::scrollByLines(int lines) {
    if (lines == 0) return;
    const int before = engine().scrollOffset();
    if (lines > 0) {
        engine().scrollUp(lines);
    } else {
        engine().scrollDown(-lines);
    }
    const int moved = engine().scrollOffset() - before;
    if (moved == 0) return;
    // The viewport moved down by `moved` rows, so the highlight anchored to
    // the text must move with it.
    shiftSelection(moved);
    dirty_ = true;
}

void App::Impl::shiftSelection(int dy) {
    if (!selActive_ || dy == 0) return;
    selAnchorY_ += dy;
    selEndY_ += dy;

    const int last = std::max(0, rows_ - 1);
    if ((selAnchorY_ < 0 && selEndY_ < 0) ||
        (selAnchorY_ > last && selEndY_ > last)) {
        clearSelection();
        return;
    }
    selAnchorY_ = std::clamp(selAnchorY_, 0, last);
    selEndY_ = std::clamp(selEndY_, 0, last);
}

void App::Impl::selectAt(int x, int y, int clicks) {
    selActive_ = true;
    selDragging_ = true;
    selAnchorX_ = x;
    selAnchorY_ = y;
    selEndX_ = x;
    selEndY_ = y;

    if (clicks == 2) {
        selDragging_ = false;
        const int lastCol = std::max(0, cols_ - 1);
        if (isWordCodepoint(engine().cell(x, y).cp)) {
            int sx = x;
            int ex = x;
            while (sx > 0 && isWordCodepoint(engine().cell(sx - 1, y).cp)) --sx;
            while (ex < lastCol && isWordCodepoint(engine().cell(ex + 1, y).cp)) {
                ++ex;
            }
            selAnchorX_ = sx;
            selEndX_ = ex;
        }
    } else if (clicks >= 3) {
        selDragging_ = false;
        selAnchorX_ = 0;
        selEndX_ = std::max(0, cols_ - 1);
    }
    dirty_ = true;
}

void App::Impl::copySelection() {
    if (!hasSelection()) return;
    const SelRange r = selection();
    const std::string text = engine().toUtf8(r.startX, r.startY, r.endX, r.endY);
    if (text.empty()) return;
    if (!SDL_SetClipboardText(text.c_str())) {
        logWarn("clipboard write failed: %s", SDL_GetError());
    }
    dirty_ = true;
}

void App::Impl::pasteClipboard() {
    char* text = SDL_GetClipboardText();
    if (!text) {
        logWarn("clipboard read failed: %s", SDL_GetError());
        return;
    }
    if (*text) {
        engine().scrollToBottom();
        engine().sendPaste(text);
        clearSelection();
        resetCursorBlink();
        dirty_ = true;
    }
    SDL_free(text);
}

void App::Impl::syncTitle() {
    if (!window_) return;

    // Background tabs can rename themselves too: their labels must follow.
    bool labelsChanged = false;
    for (const std::unique_ptr<Tab>& tab : tabs_) {
        if (!tab->engine) continue;
        if (tab->engine->title() != tab->title) {
            tab->title = tab->engine->title();
            labelsChanged = true;
        }
    }
    if (labelsChanged) dirty_ = true;

    const Tab* tab = activeTab();
    const std::string title =
        tab ? (tab->title.empty()
                   ? std::string(tr(uiLanguage_, "Shell ", "终端 ")) +
                         std::to_string(tab->number)
                   : tab->title)
            : "popterm";
    if (title == windowTitle_) return;
    windowTitle_ = title;
    SDL_SetWindowTitle(window_, windowTitle_.c_str());
}

void App::Impl::handleKeyDown(const SDL_Event& event) {
    const uint32_t key = static_cast<uint32_t>(event.key.key);
    const uint16_t mods = static_cast<uint16_t>(event.key.mod);

    // Any key dismisses the menu first; Escape is swallowed, everything else
    // continues to the terminal.
    if (menuOpen_) {
        const bool escape = key == SDLK_ESCAPE;
        closeContextMenu();
        if (escape) return;
    }

    // Bindings are edge-triggered. A matched chord is always consumed: the
    // action fires on the physical press only, and its auto-repeats are
    // swallowed instead of falling through to the terminal (holding copy or
    // Ctrl-Tab must not send control bytes to the shell). Keys that match no
    // binding keep their normal terminal repeat.
    const bool repeat = event.key.repeat != 0;
    auto runBinding = [&](const HotkeySpec& spec, auto&& action) {
        const bool matched = hotkeyMatches(spec, key, mods);
        if (!bindingConsumed(matched, repeat)) return false;
        if (!repeat) action();
        return true;
    };

    if (runBinding(bindings_.settings, [&] { openSettings(); })) return;
    if (runBinding(bindings_.newTab, [&] { addTab(); })) return;
    if (runBinding(bindings_.closeTab, [&] {
            if (!tabs_.empty()) closeTab(active_);
        })) {
        return;
    }
    if (runBinding(bindings_.nextTab, [&] {
            if (tabs_.size() > 1) {
                activateTab((active_ + 1) % tabs_.size());
            }
        })) {
        return;
    }
    if (runBinding(bindings_.prevTab, [&] {
            if (tabs_.size() > 1) {
                activateTab((active_ + tabs_.size() - 1) % tabs_.size());
            }
        })) {
        return;
    }
    if (tabs_.empty()) return;
    if (runBinding(bindings_.copy, [&] { copySelection(); })) return;
    if (runBinding(bindings_.paste, [&] { pasteClipboard(); })) return;
    if (runBinding(bindings_.scrollUp, [&] { scrollByLines(1); })) return;
    if (runBinding(bindings_.scrollDown, [&] { scrollByLines(-1); })) return;
    if (runBinding(bindings_.scrollTop, [&] {
            scrollByLines(engine().historyLines());
        })) {
        return;
    }
    if (runBinding(bindings_.scrollBottom, [&] {
            engine().scrollToBottom();
            dirty_ = true;
        })) {
        return;
    }
    if (runBinding(bindings_.pageUp, [&] {
            scrollByLines(std::max(1, rows_ - 1));
        })) {
        return;
    }
    if (runBinding(bindings_.pageDown, [&] {
            scrollByLines(-std::max(1, rows_ - 1));
        })) {
        return;
    }

    // Everything else belongs to the application and brings the live screen
    // back into view.
    engine().scrollToBottom();
    clearSelection();
    resetCursorBlink();
    engine().keyEvent(key, mods, true);
}

void App::Impl::handleMouseMotion(const SDL_Event& event) {
    updateTabBarHover(event.motion.x, event.motion.y);
    if (tabBarHeight() > 0 &&
        event.motion.y < static_cast<float>(tabBarHeight())) {
        return;
    }
    if (tabs_.empty()) return;
    if (menuOpen_) {
        refreshContextMenuLayout();
        const int hover = menuItemAt(event.motion.x, event.motion.y);
        if (hover != menuHover_) {
            menuHover_ = hover;
            dirty_ = true;
        }
        return;
    }
    if (selDragging_) {
        const int x = cellX(event.motion.x);
        const int y = cellY(event.motion.y);
        if (x != selEndX_ || y != selEndY_) {
            selEndX_ = x;
            selEndY_ = y;
            dirty_ = true;
        }
        return;
    }
    engine().mouseMove(cellX(event.motion.x), cellY(event.motion.y),
                      static_cast<uint16_t>(SDL_GetModState()));
}

void App::Impl::handleMouseButton(const SDL_Event& event) {
    // The context menu may overlap the strip; while it is open it owns the
    // click, otherwise a menu item drawn in the top rows would activate a tab.
    // An active selection drag owns the release too: letting the strip swallow
    // a release over the bar would leave selDragging_ stuck.
    if (!menuOpen_ && !selDragging_ && handleTabBarButton(event)) return;
    if (tabs_.empty()) return;
    // Keep the hit-test in step with the width recomputed for the current
    // labels (a config reload can switch the UI language while it is open).
    if (menuOpen_) refreshContextMenuLayout();

    const uint16_t mods = static_cast<uint16_t>(SDL_GetModState());
    const bool shift = (mods & SDL_KMOD_SHIFT) != 0;
    const bool reportMouse =
        engine().modes().mouseMode != 0 && engine().scrollOffset() == 0;

    // Right button: open the inline menu, unless the application owns the
    // mouse (then shift+right-click still opens it).
    if (event.button.button == SDL_BUTTON_RIGHT) {
        if (reportMouse && !shift) {
            engine().mouseButton(3, event.button.down, mods);
            return;
        }
        if (event.button.down) {
            if (menuOpen_) {
                closeContextMenu();
            } else {
                openContextMenu(event.button.x, event.button.y);
            }
        }
        return;
    }

    if (event.button.button == SDL_BUTTON_LEFT) {
        if (event.button.down && menuOpen_) {
            const int item = menuItemAt(event.button.x, event.button.y);
            if (item == 0) {
                if (hasSelection()) copySelection();
            } else if (item == 1) {
                pasteClipboard();
            } else if (item == 2) {
                closeContextMenu();
                menuClickConsumed_ = true;
                openSettings();
                return;
            }
            closeContextMenu();
            menuClickConsumed_ = true;
            return;
        }
        if (!event.button.down && menuClickConsumed_) {
            menuClickConsumed_ = false;
            return;
        }

        const int x = cellX(event.button.x);
        const int y = cellY(event.button.y);
        if (reportMouse && !shift) {
            engine().mouseButton(1, event.button.down, mods);
            return;
        }
        if (event.button.down) {
            const uint64_t now = SDL_GetTicks();
            if (now - lastClickMs_ < 400 && x == lastClickX_ &&
                y == lastClickY_) {
                ++clickCount_;
                if (clickCount_ > 3) clickCount_ = 1;
            } else {
                clickCount_ = 1;
            }
            lastClickMs_ = now;
            lastClickX_ = x;
            lastClickY_ = y;
            selectAt(x, y, clickCount_);
        } else {
            if (selDragging_) {
                // Release may land in the tab strip after dragging upwards;
                // cellY() clamps it to the top row, finishing the drag.
                selEndX_ = cellX(event.button.x);
                selEndY_ = cellY(event.button.y);
            }
            selDragging_ = false;
            const SelRange r = selection();
            if (clickCount_ == 1 && r.startX == r.endX && r.startY == r.endY) {
                clearSelection();
            }
            dirty_ = true;
        }
        return;
    }

    if (reportMouse) {
        engine().mouseButton(event.button.button, event.button.down, mods);
    }
}

void App::Impl::handleMouseWheel(const SDL_Event& event) {
    if (tabBarHeight() > 0 &&
        event.wheel.mouse_y < static_cast<float>(tabBarHeight())) {
        return;
    }
    if (tabs_.empty()) return;
    if (menuOpen_) closeContextMenu();
    const uint16_t mods = static_cast<uint16_t>(SDL_GetModState());
    const float dy = event.wheel.y;
    if (dy == 0.0f) return;

    int steps = static_cast<int>(std::lround(dy));
    if (steps == 0) steps = dy > 0.0f ? 1 : -1;
    const bool shift = (mods & SDL_KMOD_SHIFT) != 0;

    const TermModes& modes = engine().modes();
    if (modes.mouseMode != 0 && engine().scrollOffset() == 0 && !shift) {
        engine().mouseWheel(steps, mods);
        return;
    }

    // Full-screen applications own the alternate screen: with no mouse
    // reporting, the wheel becomes Up/Down, like xterm's alternate scroll.
    if (modes.altScreen && !shift) {
        const uint32_t key = steps > 0 ? SDLK_UP : SDLK_DOWN;
        const int count = std::min(steps > 0 ? steps : -steps, 10);
        for (int i = 0; i < count; ++i) engine().keyEvent(key, 0, true);
        resetCursorBlink();
        return;
    }

    scrollByLines(steps * 3);
}

void App::Impl::handleTextEditing(const SDL_Event& event) {
    preedit_ = event.edit.text ? event.edit.text : "";
    preeditActive_ = !preedit_.empty();
    dirty_ = true;
}

void App::Impl::clearPreedit() {
    if (!preeditActive_ && preedit_.empty()) return;
    preedit_.clear();
    preeditActive_ = false;
    dirty_ = true;
}

// Keeps the native IME candidate window next to the terminal cursor. The
// rectangle is in window points, the same space the renderer uses.
void App::Impl::updateTextInputArea() {
    if (!window_) return;
    const Tab* tab = activeTab();
    const bool hasCursor = tab && tab->engine;
    const CursorState cur =
        hasCursor ? tab->engine->cursor() : CursorState{};
    const bool show =
        hasCursor && wc_.isVisible() && focused_ && cur.visible;

    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    if (show) {
        const int cw = std::max(1, renderer_.cellWidth());
        const int ch = std::max(1, renderer_.cellHeight());
        const int padding = std::max(0, cfg_.paddingPx);
        x = padding + std::clamp(cur.x, 0, std::max(0, cols_ - 1)) * cw;
        y = padding + tabBarHeight() +
            std::clamp(cur.y, 0, std::max(0, rows_ - 1)) * ch;
        w = cw;
        h = ch;
    }

    if (x == inputAreaX_ && y == inputAreaY_ && w == inputAreaW_ &&
        h == inputAreaH_) {
        return;
    }
    inputAreaX_ = x;
    inputAreaY_ = y;
    inputAreaW_ = w;
    inputAreaH_ = h;

    if (show) {
        const SDL_Rect rect{x, y, w, h};
        SDL_SetTextInputArea(window_, &rect, 0);
    } else {
        SDL_SetTextInputArea(window_, nullptr, 0);
    }
}

void App::Impl::openContextMenu(float x, float y) {
    menuX_ = static_cast<int>(x);
    menuY_ = static_cast<int>(y);
    menuOpen_ = true;
    refreshContextMenuLayout();
    menuHover_ = menuItemAt(x, y);
    dirty_ = true;
}

// Labels can change while the menu is open (language reload): recompute the
// panel size from the current labels and keep it on screen. Called from the
// render path and before every menu hit-test, so both agree.
void App::Impl::refreshContextMenuLayout() {
    if (!menuOpen_) return;
    const int cw = std::max(1, renderer_.cellWidth());
    const int ch = std::max(1, renderer_.cellHeight());
    const UiLanguage lang = uiLanguage_;
    const int widest = std::max(
        {tabTextWidth(tr(lang, "Copy", "复制"), cw),
         tabTextWidth(tr(lang, "Paste", "粘贴"), cw),
         tabTextWidth(tr(lang, "Settings", "设置"), cw)});
    menuItemH_ = contextMenuItemHeight(ch);
    menuW_ = contextMenuWidth(cw, widest);
    menuH_ = menuItemH_ * 3 + 2 * kMenuPadding;

    int ww = cfg_.window.widthPx;
    int wh = cfg_.window.heightPx;
    if (window_ && !SDL_GetWindowSize(window_, &ww, &wh)) {
        ww = cfg_.window.widthPx;
        wh = cfg_.window.heightPx;
    }
    // Never let the panel (and therefore its text) leave the window.
    menuW_ = std::clamp(menuW_, 1, std::max(1, ww - 4));
    menuH_ = std::clamp(menuH_, 1, std::max(1, wh - 4));
    menuX_ = std::clamp(menuX_, 2, std::max(2, ww - menuW_ - 2));
    menuY_ = std::clamp(menuY_, 2, std::max(2, wh - menuH_ - 2));
}

void App::Impl::closeContextMenu() {
    if (!menuOpen_) return;
    menuOpen_ = false;
    menuHover_ = -1;
    dirty_ = true;
}

int App::Impl::menuItemAt(float x, float y) const {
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
    if (index < 0 || index >= 3) return -1;
    // Rows cut off by a height-clamped panel are not drawn, so they must not
    // be clickable either.
    if ((index + 1) * menuItemH_ + kMenuPadding > menuH_) return -1;
    return index;
}

void App::Impl::handleEvent(const SDL_Event& event) {
    // Moving the window to a display with another backing scale changes the
    // device pixel ratio; the font atlas has to follow it.
    if (event.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED ||
        event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
        refreshPixelDensity();
    }

    // While the settings panel is open it owns all input; the terminal keeps
    // rendering behind it but receives nothing.
    if (settingsOpen_) {
        settings_.processEvent(event);
        switch (event.type) {
            case SDL_EVENT_QUIT:
                running_ = false;
                break;
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                closeSettings();
                hideWindow();
                break;
            case SDL_EVENT_WINDOW_FOCUS_GAINED:
                focused_ = true;
                if (Tab* tab = activeTab(); tab && tab->engine) {
                    tab->engine->focusEvent(true);
                }
                if (!SDL_TextInputActive(window_) &&
                    !SDL_StartTextInput(window_)) {
                    logWarn("SDL_StartTextInput failed: %s", SDL_GetError());
                }
                dirty_ = true;
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                focused_ = false;
                if (Tab* tab = activeTab(); tab && tab->engine) {
                    tab->engine->focusEvent(false);
                }
                clearPreedit();
                dirty_ = true;
                if (cfg_.hideOnFocusLoss) {
                    if (cfg_.hideDelayMs > 0) {
                        hideDeadlineMs_ =
                            SDL_GetTicks() +
                            static_cast<uint64_t>(cfg_.hideDelayMs);
                    } else {
                        closeSettings();
                        hideWindow();
                    }
                }
                break;
            case SDL_EVENT_WINDOW_RESIZED:
                onWindowResized(event.window.data1, event.window.data2);
                break;
            default:
                break;
        }
        return;
    }

    // No live session (last tab closed while the window is still animating
    // out): keep the window plumbing responsive but touch no engine. Settings
    // creation and tab shortcuts still work here, which is what lets a stranded
    // popup recover.
    if (tabs_.empty()) {
        switch (event.type) {
            case SDL_EVENT_QUIT:
                running_ = false;
                break;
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
        case SDL_EVENT_QUIT:
            running_ = false;
            break;

        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            // Closing the popup hides it; the resident process keeps running.
            hideWindow();
            break;

        case SDL_EVENT_KEY_DOWN:
            handleKeyDown(event);
            dirty_ = true;
            break;

        case SDL_EVENT_KEY_UP:
            engine().keyEvent(event.key.key,
                             static_cast<uint16_t>(event.key.mod), false);
            break;

        case SDL_EVENT_TEXT_INPUT:
            clearPreedit();
            if (event.text.text) {
                engine().scrollToBottom();
                engine().textInput(event.text.text);
                resetCursorBlink();
            }
            dirty_ = true;
            break;

        case SDL_EVENT_TEXT_EDITING:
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
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            focused_ = event.type == SDL_EVENT_WINDOW_FOCUS_GAINED;
            engine().focusEvent(focused_);
            if (focused_) {
                if (!SDL_TextInputActive(window_) &&
                    !SDL_StartTextInput(window_)) {
                    logWarn("SDL_StartTextInput failed: %s", SDL_GetError());
                }
            } else {
                clearPreedit();
                closeContextMenu();
                SDL_ClearComposition(window_);
                SDL_StopTextInput(window_);
                SDL_SetTextInputArea(window_, nullptr, 0);
                inputAreaX_ = inputAreaY_ = inputAreaW_ = inputAreaH_ = -1;
            }
            dirty_ = true;
            if (focused_) {
                hideDeadlineMs_ = 0;
            } else if (cfg_.hideOnFocusLoss) {
                if (cfg_.hideDelayMs > 0) {
                    hideDeadlineMs_ =
                        SDL_GetTicks() +
                        static_cast<uint64_t>(cfg_.hideDelayMs);
                } else {
                    hideWindow();
                }
            }
            break;

        case SDL_EVENT_WINDOW_RESIZED:
            onWindowResized(event.window.data1, event.window.data2);
            break;

        case SDL_EVENT_WINDOW_SHOWN:
        case SDL_EVENT_WINDOW_EXPOSED:
            dirty_ = true;
            break;

        default:
            break;
    }
}

void App::Impl::loadBindings() {
    auto parse = [](const std::string& text, const char* name,
                    const char* fallback, HotkeySpec* out) {
        if (text.empty()) {
            *out = HotkeySpec{};  // explicitly disabled
            return;
        }
        std::string err;
        HotkeySpec spec;
        if (parseHotkey(text, &spec, &err)) {
            *out = spec;
            return;
        }
        logWarn("keys.%s: invalid '%s' (%s); using %s", name, text.c_str(),
                err.c_str(), fallback);
        err.clear();
        if (!parseHotkey(fallback, &spec, &err)) *out = HotkeySpec{};
    };

    parse(cfg_.keyScrollUp, "scroll_up", "ctrl+shift+up", &bindings_.scrollUp);
    parse(cfg_.keyScrollDown, "scroll_down", "ctrl+shift+down",
          &bindings_.scrollDown);
    parse(cfg_.keyPageUp, "page_up", "shift+pageup", &bindings_.pageUp);
    parse(cfg_.keyPageDown, "page_down", "shift+pagedown", &bindings_.pageDown);
    parse(cfg_.keyScrollTop, "scroll_top", "ctrl+shift+home",
          &bindings_.scrollTop);
    parse(cfg_.keyScrollBottom, "scroll_bottom", "ctrl+shift+end",
          &bindings_.scrollBottom);
    parse(cfg_.keyCopy, "copy", kDefaultCopyKey, &bindings_.copy);
    parse(cfg_.keyPaste, "paste", kDefaultPasteKey, &bindings_.paste);
    parse(cfg_.keySettings, "settings", kDefaultSettingsKey,
          &bindings_.settings);
    parse(cfg_.keyNewTab, "new_tab", kDefaultNewTabKey, &bindings_.newTab);
    parse(cfg_.keyCloseTab, "close_tab", kDefaultCloseTabKey,
          &bindings_.closeTab);
    parse(cfg_.keyNextTab, "next_tab", kDefaultNextTabKey, &bindings_.nextTab);
    parse(cfg_.keyPrevTab, "prev_tab", kDefaultPrevTabKey, &bindings_.prevTab);
}

void App::Impl::applyWindowChrome() {
    if (!window_ || !platform_ || !platform_->applyWindowChrome) return;
    platform_->applyWindowChrome(window_, cfg_.window.cornerRadiusPx,
                                 cfg_.window.shadow);
    dirty_ = true;
}

std::string App::Impl::configPath() const {
    return cfg_.path.empty() ? Config::defaultPath() : cfg_.path;
}

void App::Impl::openSettings() {
    if (settingsOpen_ || !window_ || !sdlRenderer_) return;

    const int64_t start = benchEnabled_ ? steadyNs() : 0;
    std::string err;
    if (!settings_.init(window_, sdlRenderer_, cfg_, &err)) {
        logWarn("settings: %s", err.c_str());
        return;
    }
    if (benchEnabled_ && start != 0) {
        logInfo("bench: settings-ui init %.1f ms",
                static_cast<double>(steadyNs() - start) / 1e6);
    }

    settingsSnapshot_ = cfg_;
    settingsDraft_ = cfg_;
    settings_.open(cfg_);
    settingsOpen_ = true;
    // The panel owns the window now; a queued prompt-show must not fight it.
    pendingShow_ = false;
    tabBarPressConsumed_ = false;
    logInfo("settings panel opened");
    clearPreedit();
    clearTabBarHover();
    resetClickState();
    closeContextMenu();
    noteShowRequest();
    wc_.show();
    dirty_ = true;
}

void App::Impl::closeSettings() {
    // The press state refers to UI that is no longer on screen; never let it
    // swallow the next terminal release.
    tabBarPressConsumed_ = false;
    clearTabBarHover();
    if (!settingsOpen_) return;
    settingsOpen_ = false;
    // Free the ImGui context and its (CJK-sized) font atlas now rather than
    // keeping it resident for the whole process. The next open lazily builds a
    // fresh context; the SDL3 backend supports init/shutdown cycling.
    settings_.shutdown();
    dirty_ = true;
    // Settings may be the only content left after the last tab closed.
    if (tabs_.empty() && wc_.visibility() != Visibility::Hidden) hideWindow();
}

void App::Impl::applySettings() {
    const std::string path = configPath();
    const auto updates = settingsDraft_.diff(settingsSnapshot_);
    if (!updates.empty()) {
        std::string err;
        if (!Config::patchFile(path, updates, &err)) {
            // Use the language the user is editing in, not the still-active
            // one: switching to Chinese and failing the save must say so in
            // Chinese.
            settings_.setStatus(
                std::string(tr(resolveUiLanguage(settingsDraft_.language),
                               "Save failed: ", "保存失败：")) +
                err);
            dirty_ = true;
            return;
        }
    }
    applyConfig(settingsDraft_);
    closeSettings();
    logInfo("settings saved to %s (%zu change%s)", path.c_str(), updates.size(),
            updates.size() == 1 ? "" : "s");
}

void App::Impl::applyConfig(Config next) {
    const UiLanguage oldLanguage = uiLanguage_;
    cfg_ = std::move(next);
    const UiLanguage newLanguage = resolveUiLanguage(cfg_.language);
    uiLanguage_ = newLanguage;

    for (const std::unique_ptr<Tab>& tab : tabs_) {
        if (!tab->engine) continue;
        tab->engine->setScrollbackLimit(
            static_cast<size_t>(std::max(0, cfg_.scrollbackBytes)));
        tab->engine->setCursorDefaults(cfg_.cursorShape, cfg_.cursorBlink);
    }
    loadBindings();
    clearSelection();
    // Menu labels are localized: recomputing happens every frame, but a
    // language switch also invalidates the position the user opened it at.
    if (oldLanguage != newLanguage) closeContextMenu();
    // Font metrics / padding / tab-bar height may have moved every tab rect.
    clearTabBarHover();
    resetClickState();
    tabBarPressConsumed_ = false;
    inputAreaX_ = inputAreaY_ = inputAreaW_ = inputAreaH_ = -1;

    renderer_.setTheme(cfg_.theme);

    std::string fontErr;
    if (!renderer_.setFont(displayFont(), &fontErr)) {
        logWarn("font reload failed: %s", fontErr.c_str());
    }

    wc_.setSpec(cfg_.window);
    applyWindowChrome();
    registerHotkey();

    // Font metrics, padding and the tab bar height may have changed the grid.
    int w = 0;
    int h = 0;
    if (SDL_GetWindowSize(window_, &w, &h)) {
        computeGrid(w, h);
        resizeTabs();
        int contentW = 0;
        int contentH = 0;
        contentSize(&contentW, &contentH);
        wc_.setContentSize(contentW, contentH);
        // A hidden window keeps its old size until the next show; make the
        // renderer's logical size match the size it will settle at so the
        // animation is not drawn in a stale coordinate space.
        if (wc_.visibility() == Visibility::Hidden) {
            updateLogicalPresentation(contentW, contentH);
        }
    }

    for (const std::unique_ptr<Tab>& tab : tabs_) {
        if (tab->engine) tab->engine->markAllDirty();
    }
    dirty_ = true;
}

void App::Impl::showWindow() {
    if (!ensureTab()) {
        // No shell could be created: stay hidden rather than presenting an
        // empty window. The hotkey/IPC command can retry.
        logError("no terminal session available; popup stays hidden");
        pendingShow_ = false;
        return;
    }

    // A popup that opens empty and fills in a moment later looks broken. The
    // shell paints its prompt a few hundred ms after spawn (prompt frameworks
    // re-source their config), so wait for that first output, capped so a
    // silent command cannot keep the window hidden.
    const Tab* tab = activeTab();
    if (!tab || !tab->engine) {
        pendingShow_ = false;
        return;
    }
    if (!tab->gotOutput) {
        pendingShow_ = true;
        pendingShowDeadlineMs_ = SDL_GetTicks() + kPromptWaitMs;
        return;
    }
    pendingShow_ = false;
    wc_.show();
}

void App::Impl::toggleWindow() {
    if (pendingShow_) {
        // Second press while waiting: show now instead of toggling twice.
        pendingShow_ = false;
        wc_.show();
        return;
    }
    if (wc_.isVisible() || wc_.isAnimating()) {
        hideWindow();
        return;
    }
    showWindow();
}

void App::Impl::noteShowRequest() {
    if (!benchEnabled_) return;
    // Only a hidden -> shown transition counts as a wake-up.
    if (wc_.isVisible() || wc_.isAnimating()) return;
    showRequestNs_ = steadyNs();
    benchShowFrameLogged_ = false;
}

void App::Impl::handleCommand(std::string_view command) {
    command = trimView(command);
    if (command == "toggle") {
        noteShowRequest();
        toggleWindow();
    } else if (command == "show") {
        noteShowRequest();
        showWindow();
    } else if (command == "hide") {
        closeSettings();
        hideWindow();
    } else if (command == "settings") {
        noteShowRequest();
        showWindow();
        openSettings();
    } else if (command == "reload") {
        reloadConfig();
    } else if (command == "quit") {
        running_ = false;
    } else if (!command.empty()) {
        logWarn("ipc: unknown command '%s'",
                std::string(command).c_str());
    }
}

void App::Impl::reloadConfig() {
    const std::string path = configPath();
    std::string err;
    Config next = Config::load(path, &err);
    if (!err.empty()) {
        logWarn("config reload: %s", err.c_str());
    }
    applyConfig(std::move(next));
    logInfo("config reloaded from %s", path.c_str());
}

void App::Impl::renderFrame() {
    syncLogicalPresentation();

    // Draw in the renderer's logical space (the grid-fitted content size), not
    // the window size: during the show/hide animation the window is mid-resize
    // while the frame keeps its settled layout and is scaled to fit.
    int w = 0;
    int h = 0;
    if (!SDL_GetRenderLogicalPresentation(sdlRenderer_, &w, &h, nullptr) ||
        w <= 0 || h <= 0) {
        contentSize(&w, &h);
    }

    const Rgb background = resolveColor(cfg_.theme.defaultBg, cfg_.theme);
    checkSdl(SDL_SetRenderDrawColor(sdlRenderer_, background.r, background.g,
                                    background.b, 255),
             warnedDrawColor_, "SDL_SetRenderDrawColor");
    checkSdl(SDL_RenderClear(sdlRenderer_), warnedClear_, "SDL_RenderClear");
    checkSdl(SDL_SetRenderDrawBlendMode(sdlRenderer_, SDL_BLENDMODE_BLEND),
             warnedBlend_, "SDL_SetRenderDrawBlendMode");

    // The last tab may be gone (hide animation) or settings may be open with
    // no session at all: draw the background first, then the settings panel,
    // instead of returning before it.
    Tab* active = activeTab();
    VTermEngine* term =
        (active && active->engine) ? active->engine.get() : nullptr;

    if (term) {
        const SelRange selRange = selection();

        PreeditOverlay preeditOverlay;
        const PreeditOverlay* preedit = nullptr;
        if (preeditActive_ && !preedit_.empty()) {
            const CursorState cur = term->cursor();
            if (cur.visible) {
                preeditOverlay.text = preedit_;
                preeditOverlay.x = cur.x;
                preeditOverlay.y = cur.y;
                preedit = &preeditOverlay;
            }
        }

        MenuOverlay menuOverlay;
        const MenuOverlay* menu = nullptr;
        if (menuOpen_) {
            refreshContextMenuLayout();
            menuOverlay.x = menuX_;
            menuOverlay.y = menuY_;
            menuOverlay.w = menuW_;
            menuOverlay.h = menuH_;
            menuOverlay.itemHeight = menuItemH_;
            menuOverlay.hovered = menuHover_;
            menuOverlay.copyEnabled = hasSelection();
            const UiLanguage lang = uiLanguage_;
            menuOverlay.copyLabel = tr(lang, "Copy", "复制");
            menuOverlay.pasteLabel = tr(lang, "Paste", "粘贴");
            menuOverlay.settingsLabel = tr(lang, "Settings", "设置");
            menu = &menuOverlay;
        }

        const TabBarOverlay tabBar = buildTabBar(w);
        renderer_.draw(*term, w, h, std::max(0, cfg_.paddingPx), focused_,
                       hasSelection() ? &selRange : nullptr, cursorOn_,
                       preedit, menu,
                       tabBar.height > 0 ? &tabBar : nullptr);
    }

    SettingsWindow::Action settingsAction = SettingsWindow::Action::None;
    if (settingsOpen_) {
        settingsAction = settings_.frame(&settingsDraft_, configPath());
    }

    // Clear the repaint request before presenting. The actions below run
    // after the present and set dirty_ again (Cancel/Esc closes the panel; a
    // theme-only Apply re-renders the already-visible panel). Clearing it at
    // the end of the frame would discard that request and leave the old frame
    // on screen whenever no blink timer forces a redraw.
    dirty_ = false;
    checkSdl(SDL_RenderPresent(sdlRenderer_), warnedPresent_,
             "SDL_RenderPresent");

    // Apply after presenting so the frame the user clicked stays intact even
    // when applying changes the font atlas or window geometry.
    if (settingsAction == SettingsWindow::Action::Apply) {
        applySettings();
    } else if (settingsAction == SettingsWindow::Action::Cancel) {
        closeSettings();
    }

    if (benchEnabled_) {
        const int64_t now = steadyNs();
        if (!benchFirstFrameLogged_) {
            benchFirstFrameLogged_ = true;
            logInfo("bench: first frame after %.1f ms",
                    static_cast<double>(now - runStartNs_) / 1e6);
        }
        if (showRequestNs_ != 0 && !benchShowFrameLogged_) {
            benchShowFrameLogged_ = true;
            logInfo("bench: show -> first frame %.2f ms",
                    static_cast<double>(now - showRequestNs_) / 1e6);
        }
    }

    if (term) term->clearDamage();
}

App::App() : impl_(std::make_unique<Impl>()) {}

App::~App() = default;

int App::run(std::string_view initialCommand) {
    return impl_->run(initialCommand);
}

}  // namespace pt
