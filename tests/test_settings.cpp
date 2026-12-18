// SettingsWindow header-drag state: the 4 pt threshold, disabled fallback and
// ImGui mouse reset after a compositor move that swallows the pointer-up.
//
// SDL runs with its dummy video driver, so no display or compositor is needed.
#include <SDL3/SDL.h>

#include <cstdio>
#include <string_view>

#include "app/ConfigSchema.h"
#include "ui/SettingsWindow.h"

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

class Harness {
public:
    explicit Harness(SettingsWindow& settings)
        : settings_(settings),
          windowId_(SDL_GetWindowID(settings.window())) {}

    void motion(float x, float y) {
        SDL_Event event{};
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = windowId_;
        event.motion.which = 0;
        event.motion.x = x;
        event.motion.y = y;
        settings_.processEvent(event);
        settle();
    }

    void button(float x, float y, bool down) {
        SDL_Event event{};
        event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN
                          : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.windowID = windowId_;
        event.button.which = 0;
        event.button.button = SDL_BUTTON_LEFT;
        event.button.down = down;
        event.button.clicks = 1;
        event.button.x = x;
        event.button.y = y;
        settings_.processEvent(event);
        settle();
    }

    void frame() {
        const SettingsWindow::FrameResult result =
            settings_.frame(&draft_, "");
        CHECK(!result.close);
    }

    void settle() {
        frame();
        frame();
    }

private:
    SettingsWindow& settings_;
    Uint32 windowId_;
    Config draft_ = defaultConfig();
};

constexpr float kHeaderX = 400.0f;
constexpr float kHeaderY = 30.0f;

void testThresholdAndDisabledMode() {
    SettingsWindow settings;
    const Config cfg = defaultConfig();
    if (!settings.init(cfg, Rect{0, 0, 1536, 960},
                       Rect{0, 0, 1536, 960}, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);

    int calls = 0;
    SettingsWindow::WindowDragMode mode =
        SettingsWindow::WindowDragMode::Disabled;
    settings.setWindowMoveCallback(
        [&calls, &mode](SDL_Window*) {
            ++calls;
            return mode;
        });

    Harness h(settings);
    h.frame();
    h.motion(kHeaderX, kHeaderY);
    h.button(kHeaderX, kHeaderY, true);
    CHECK(calls == 0);

    // A 2 pt wobble stays below the threshold.
    h.motion(kHeaderX + 2.0f, kHeaderY);
    CHECK(calls == 0);

    // Crossing 4 pt invokes the callback once; Disabled does not arm a drag.
    h.motion(kHeaderX + 5.0f, kHeaderY);
    CHECK(calls == 1);
    h.motion(kHeaderX + 20.0f, kHeaderY);
    CHECK(calls == 1);

    h.button(kHeaderX + 20.0f, kHeaderY, false);
    h.motion(kHeaderX, kHeaderY);
    CHECK(calls == 1);

    // Every new press gets its own threshold, including without a callback.
    settings.setWindowMoveCallback(nullptr);
    h.button(kHeaderX, kHeaderY, true);
    h.motion(kHeaderX + 5.0f, kHeaderY);
    h.button(kHeaderX + 5.0f, kHeaderY, false);

    settings.shutdown();
}

void testCompositorMoveResetsImGuiMouse() {
    SettingsWindow settings;
    const Config cfg = defaultConfig();
    if (!settings.init(cfg, Rect{0, 0, 1536, 960},
                       Rect{0, 0, 1536, 960}, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);

    int calls = 0;
    SettingsWindow::WindowDragMode mode =
        SettingsWindow::WindowDragMode::Compositor;
    settings.setWindowMoveCallback(
        [&calls, &mode](SDL_Window*) {
            ++calls;
            return mode;
        });

    Harness h(settings);
    h.frame();
    h.motion(kHeaderX, kHeaderY);
    h.button(kHeaderX, kHeaderY, true);
    h.motion(kHeaderX + 5.0f, kHeaderY);
    CHECK(calls == 1);

    // The compositor move swallowed the pointer-up: no release event arrives.
    // The mouse state was cleared, so a fresh press still starts a new drag.
    h.motion(kHeaderX, kHeaderY);
    h.button(kHeaderX, kHeaderY, true);
    CHECK(calls == 1);
    h.motion(kHeaderX + 5.0f, kHeaderY);
    CHECK(calls == 2);

    // Releasing the second gesture returns to idle.
    h.button(kHeaderX + 5.0f, kHeaderY, false);
    h.motion(kHeaderX, kHeaderY);
    h.button(kHeaderX, kHeaderY, true);
    h.motion(kHeaderX + 2.0f, kHeaderY);
    CHECK(calls == 2);
    h.button(kHeaderX + 2.0f, kHeaderY, false);

    settings.shutdown();
}

// The popup's stale anchor rect still names the old display, but the usable
// bounds passed for the current display cap the settings size and keep the
// panel on that display.
void testInitFollowsCurrentDisplayBounds() {
    SettingsWindow settings;
    const Config cfg = defaultConfig();
    constexpr Rect kSecondDisplay{1920, 0, 800, 500};
    constexpr Rect kStaleAnchor{0, 0, 1920, 1080};
    if (!settings.init(cfg, kSecondDisplay, kStaleAnchor, false)) {
        CHECK(false);
        return;
    }
    SDL_Window* window = settings.window();
    CHECK(window != nullptr);
    if (!window) {
        settings.shutdown();
        return;
    }
    int w = 0;
    int h = 0;
    CHECK(SDL_GetWindowSize(window, &w, &h));
    // 800x500 minus 16 px margins on both sides.
    CHECK(w <= 768);
    CHECK(h <= 468);
    int x = 0;
    int y = 0;
    if (SDL_GetWindowPosition(window, &x, &y)) {
        CHECK(x >= kSecondDisplay.x);
        CHECK(x + w <= kSecondDisplay.x + kSecondDisplay.w);
        CHECK(y >= kSecondDisplay.y);
        CHECK(y + h <= kSecondDisplay.y + kSecondDisplay.h);
    }
    settings.shutdown();
}

void testUiFontReload() {
    SettingsWindow settings;
    Config cfg = defaultConfig();
    if (!settings.init(cfg, Rect{0, 0, 1536, 960},
                       Rect{0, 0, 1536, 960}, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);

    Harness h(settings);
    h.frame();

    // Rebuilding the atlas with a new size must be safe between frames; the
    // next frame lays out with the derived small/title sizes.
    cfg.uiFont.px = 20;
    settings.reloadFonts(cfg.uiFont);
    h.frame();
    h.frame();

    // A missing path falls back to the platform UI face instead of failing.
    cfg.uiFont.path = "/tmp/popterm-no-such-ui-font.ttf";
    settings.reloadFonts(cfg.uiFont);
    h.frame();
    h.frame();

    // Unchanged font config is a no-op (and must not invalidate pointers).
    cfg.uiFont = defaultConfig().uiFont;
    settings.reloadFonts(cfg.uiFont);
    h.frame();
    settings.reloadFonts(cfg.uiFont);
    h.frame();

    settings.shutdown();
}

}  // namespace

int main() {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::printf("skipped: SDL dummy video driver unavailable: %s\n",
                    SDL_GetError());
        return 77;
    }
    const char* driver = SDL_GetCurrentVideoDriver();
    if (!driver || std::string_view(driver) != "dummy") {
        std::printf("skipped: SDL dummy video driver not selected (got %s)\n",
                    driver ? driver : "none");
        SDL_Quit();
        return 77;
    }

    testThresholdAndDisabledMode();
    testCompositorMoveResetsImGuiMouse();
    testInitFollowsCurrentDisplayBounds();
    testUiFontReload();
    SDL_Quit();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return 1;
    }
    std::printf("all tests passed\n");
    return 0;
}
