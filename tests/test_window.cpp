// WindowController: headless tests for the SDL adapter.
//
// The visibility policy itself is covered by test_presentation.cpp without any
// SDL dependency. This file covers what only the adapter can: mapping a
// PresentationFrame onto real SDL_Window calls, firing the onShown/onHidden
// edges exactly once, and the clock/deadline bookkeeping around them.
//
// SDL runs with its "dummy" video driver, so no display or compositor is
// needed. When this build of SDL has no dummy driver the suite reports the
// skip and passes; unsupported window operations (opacity, always-on-top) are
// probed and simply limit the assertions instead of failing the suite.
#include <SDL3/SDL.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string_view>

#include "app/WindowController.h"
#include "app/WindowIcon.h"
#include "platform/DisplayBounds.h"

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

bool near(float a, float b) { return std::fabs(a - b) < 1e-6f; }

constexpr Rect kScreen{0, 0, 1920, 1080};
// 960x480 content in a 1920x1080 drop-down slot with an 8 px margin:
// target (480, 8), hidden one window height plus the margin above the screen.
constexpr Rect kTarget{480, 8, 960, 480};
constexpr Rect kHidden{480, -488, 960, 480};
constexpr Rect kTarget1200{360, 8, 1200, 600};

WindowSpec makeSpec() {
    WindowSpec spec;
    spec.placement = PlacementMode::DropDownTop;
    spec.marginPx = 8;
    spec.screenPaddingPx = 16;
    spec.opacity = 1.0f;
    // Animation off: show()/hide() settle on the very next tick with no
    // interpolation, so the adapter's frame mapping is the only variable.
    spec.animation.enabled = false;
    return spec;
}

// What the active video driver actually honours. The dummy driver keeps window
// geometry but has no compositor, so opacity and always-on-top usually fail.
// Probe once so those capabilities limit the assertions instead of making the
// suite depend on the platform.
struct Capabilities {
    bool size = false;
    bool position = false;
    bool opacity = false;
};

Capabilities probeCapabilities(SDL_Window* window) {
    Capabilities caps;

    if (SDL_SetWindowSize(window, 321, 123)) {
        int w = 0;
        int h = 0;
        if (SDL_GetWindowSize(window, &w, &h) && w == 321 && h == 123) {
            caps.size = true;
        }
    }
    if (SDL_SetWindowPosition(window, 17, 23)) {
        int x = 0;
        int y = 0;
        if (SDL_GetWindowPosition(window, &x, &y) && x == 17 && y == 23) {
            caps.position = true;
        }
    }
    if (SDL_SetWindowOpacity(window, 0.5f)) {
        caps.opacity = std::fabs(SDL_GetWindowOpacity(window) - 0.5f) < 0.01f;
        SDL_SetWindowOpacity(window, 1.0f);
    }

    SDL_SetWindowSize(window, 960, 480);
    SDL_SetWindowPosition(window, 0, 0);
    return caps;
}

// One controller bound to the shared offscreen window. WindowController::init
// deliberately does not touch an existing window, so every test starts by
// hiding it and asserting from a known state.
struct Harness {
    Harness(SDL_Window* w, const Capabilities& c) : window(w), caps(c) {
        SDL_HideWindow(window);
        wc.setScreenBoundsProvider([] { return kScreen; });
        wc.onShown = [this] { ++shown; };
        wc.onHidden = [this] { ++hidden; };
    }

    Harness(const Harness&) = delete;
    Harness& operator=(const Harness&) = delete;

    ~Harness() { wc.shutdown(); }

    bool init() { return wc.init(window, makeSpec()); }

    // show() reads SDL_GetTicks(); ticking with the same clock keeps the
    // transition start and the settle on the same timeline.
    void showAndSettle() {
        wc.show();
        wc.tick(SDL_GetTicks(), true);
    }

    SDL_Window* window;
    const Capabilities& caps;
    WindowController wc;
    int shown = 0;
    int hidden = 0;
};

bool sdlHidden(SDL_Window* window) {
    return (SDL_GetWindowFlags(window) & SDL_WINDOW_HIDDEN) != 0;
}

void testInitStartsHidden(SDL_Window* window, const Capabilities& caps) {
    Harness h(window, caps);
    CHECK(h.init());

    // The app creates the popup resizable; the adapter must not strip it.
    CHECK((SDL_GetWindowFlags(window) & SDL_WINDOW_RESIZABLE) != 0);
    CHECK(h.wc.visibility() == Visibility::Hidden);
    CHECK(!h.wc.isVisible());
    CHECK(!h.wc.isAnimating());
    CHECK(h.wc.rect() == kHidden);
    CHECK(near(h.wc.opacity(), 0.0f));
    // init() resets the state machine but must not map the window.
    CHECK(sdlHidden(window));
    CHECK(h.shown == 0);
    CHECK(h.hidden == 0);
}

void testShowSettlesVisibleOnce(SDL_Window* window, const Capabilities& caps) {
    Harness h(window, caps);
    CHECK(h.init());

    h.wc.show();
    CHECK(h.wc.visibility() == Visibility::Showing);
    CHECK(!h.wc.isVisible());
    CHECK(h.shown == 0);
    // show() maps the window immediately at the start of the transition.
    CHECK(!sdlHidden(window));

    h.wc.tick(SDL_GetTicks(), true);
    CHECK(h.wc.isVisible());
    CHECK(h.shown == 1);
    CHECK(h.wc.rect() == kTarget);
    CHECK(near(h.wc.opacity(), 1.0f));

    // A second tick is a steady-state no-op: the edge fires exactly once.
    h.wc.tick(SDL_GetTicks(), true);
    CHECK(h.wc.isVisible());
    CHECK(h.shown == 1);
}

void testHideSettlesHiddenOnce(SDL_Window* window, const Capabilities& caps) {
    Harness h(window, caps);
    CHECK(h.init());
    h.showAndSettle();
    CHECK(h.wc.isVisible());

    h.wc.hide();
    CHECK(h.wc.visibility() == Visibility::Hiding);
    CHECK(h.wc.rect() == kTarget);
    CHECK(!sdlHidden(window));

    h.wc.tick(SDL_GetTicks(), true);
    CHECK(h.wc.visibility() == Visibility::Hidden);
    CHECK(!h.wc.isVisible());
    CHECK(h.hidden == 1);
    CHECK(h.wc.rect() == kHidden);
    // The settled hidden frame is mapped onto SDL_HideWindow. SDL3 has no
    // SDL_WINDOW_SHOWN flag: a hidden window carries SDL_WINDOW_HIDDEN.
    CHECK(sdlHidden(window));

    h.wc.tick(SDL_GetTicks(), true);
    CHECK(h.hidden == 1);
}

void testToggleReportsWhetherItHides(SDL_Window* window,
                                     const Capabilities& caps) {
    Harness h(window, caps);
    CHECK(h.init());

    // Hidden -> Showing is not a hide: App keeps its hover/press state.
    CHECK(!h.wc.toggle(true));
    CHECK(h.wc.visibility() == Visibility::Showing);
    h.wc.tick(SDL_GetTicks(), true);
    CHECK(h.wc.isVisible());

    // Visible -> Hiding is a hide: App clears hover/press state.
    CHECK(h.wc.toggle(true));
    CHECK(h.wc.visibility() == Visibility::Hiding);
    h.wc.tick(SDL_GetTicks(), true);
    CHECK(h.wc.visibility() == Visibility::Hidden);

    // Hiding -> Showing reverses the transition, which is not a hide either.
    h.showAndSettle();
    h.wc.hide();
    CHECK(h.wc.visibility() == Visibility::Hiding);
    CHECK(!h.wc.toggle(true));
    CHECK(h.wc.visibility() == Visibility::Showing);
    h.wc.tick(SDL_GetTicks(), true);
    CHECK(h.wc.isVisible());
}

void testContentSizeWhileVisibleResizes(SDL_Window* window,
                                        const Capabilities& caps) {
    Harness h(window, caps);
    CHECK(h.init());
    h.showAndSettle();
    CHECK(h.wc.isVisible());
    if (h.caps.size) {
        int w = 0;
        int hgt = 0;
        CHECK(SDL_GetWindowSize(window, &w, &hgt));
        CHECK(w == 960);
        CHECK(hgt == 480);
    }

    h.wc.setContentSize(1200, 600);
    CHECK(h.wc.contentWidth() == 1200);
    CHECK(h.wc.contentHeight() == 600);
    CHECK(h.wc.rect() == kTarget1200);
    CHECK(h.wc.isVisible());  // resize snaps; it never looks like a slide

    // setContentSize() returns an apply frame, so the new geometry reaches the
    // window right away and the next tick leaves it in place.
    h.wc.tick(SDL_GetTicks(), true);
    CHECK(h.wc.rect() == kTarget1200);
    CHECK(h.wc.isVisible());
    if (h.caps.size) {
        int w = 0;
        int hgt = 0;
        CHECK(SDL_GetWindowSize(window, &w, &hgt));
        CHECK(w == 1200);
        CHECK(hgt == 600);
    }
}

// A user resize (or drag-move) pins the rect; later content-size changes keep
// the origin instead of snapping back to the placement rest.
void testUserRectAndMoveTo(SDL_Window* window, const Capabilities& caps) {
    Harness h(window, caps);
    CHECK(h.init());
    h.showAndSettle();
    CHECK(h.wc.isVisible());

    h.wc.setUserRect(Rect{300, 120, 700, 400});
    CHECK(h.wc.rect() == (Rect{300, 120, 700, 400}));
    if (h.caps.position) {
        int x = 0;
        int y = 0;
        CHECK(SDL_GetWindowPosition(window, &x, &y));
        CHECK(x == 300);
        CHECK(y == 120);
    }
    if (h.caps.size) {
        int w = 0;
        int hgt = 0;
        CHECK(SDL_GetWindowSize(window, &w, &hgt));
        CHECK(w == 700);
        CHECK(hgt == 400);
    }

    h.wc.setContentSize(800, 500);
    CHECK(h.wc.rect() == (Rect{300, 120, 800, 500}));

    h.wc.moveTo(50, 60);
    CHECK(h.wc.rect() == (Rect{50, 60, 800, 500}));
    if (h.caps.position) {
        int x = 0;
        int y = 0;
        CHECK(SDL_GetWindowPosition(window, &x, &y));
        CHECK(x == 50);
        CHECK(y == 60);
    }
}

// Double-click zoom fills the usable screen area and a second toggle restores
// the pre-zoom frame; the dummy driver still records window geometry.
void testToggleZoomFillsScreenAndRestores(SDL_Window* window,
                                          const Capabilities& caps) {
    Harness h(window, caps);
    CHECK(h.init());
    h.showAndSettle();
    CHECK(h.wc.isVisible());
    CHECK(!h.wc.zoomed());

    CHECK(h.wc.toggleZoom());
    CHECK(h.wc.zoomed());
    CHECK(h.wc.rect() == kScreen);
    CHECK(h.wc.isVisible());
    if (h.caps.size) {
        int w = 0;
        int hgt = 0;
        CHECK(SDL_GetWindowSize(window, &w, &hgt));
        CHECK(w == kScreen.w);
        CHECK(hgt == kScreen.h);
    }
    if (h.caps.position) {
        int x = 0;
        int y = 0;
        CHECK(SDL_GetWindowPosition(window, &x, &y));
        CHECK(x == 0);
        CHECK(y == 0);
    }

    CHECK(!h.wc.toggleZoom());
    CHECK(!h.wc.zoomed());
    CHECK(h.wc.rect() == kTarget);
    if (h.caps.size) {
        int w = 0;
        int hgt = 0;
        CHECK(SDL_GetWindowSize(window, &w, &hgt));
        CHECK(w == kTarget.w);
        CHECK(hgt == kTarget.h);
    }
}

// On Wayland the compositor moves the window without updating SDL's reported
// position; the current display follows the window's output, not the stale
// frame rect. A zoom must fill the new display even though the old rect lies
// on the previous one.
void testToggleZoomFollowsWindowDisplay(SDL_Window* window,
                                        const Capabilities& caps) {
    constexpr Rect kDisplayA{0, 0, 1920, 1080};
    constexpr Rect kDisplayB{1920, 0, 2560, 1440};
    Rect currentDisplay = kDisplayA;

    Harness h(window, caps);
    h.wc.setScreenBoundsProvider([&currentDisplay] { return currentDisplay; });
    h.wc.setUserRectScreenProvider(
        [&currentDisplay](const Rect&) { return currentDisplay; });
    CHECK(h.init());
    h.showAndSettle();
    CHECK(h.wc.rect() == kTarget);

    currentDisplay = kDisplayB;
    CHECK(h.wc.toggleZoom());
    CHECK(h.wc.zoomed());
    CHECK(h.wc.rect() == kDisplayB);
    if (h.caps.size) {
        int w = 0;
        int hgt = 0;
        CHECK(SDL_GetWindowSize(window, &w, &hgt));
        CHECK(w == kDisplayB.w);
        CHECK(hgt == kDisplayB.h);
    }
    if (h.caps.position) {
        int x = 0;
        int y = 0;
        CHECK(SDL_GetWindowPosition(window, &x, &y));
        CHECK(x == kDisplayB.x);
        CHECK(y == kDisplayB.y);
    }
}

// A user resize after the compositor moved the window onto a smaller display
// clamps against that display, not the one holding the previous pin.
void testUserRectClampsToMovedDisplay(SDL_Window* window,
                                      const Capabilities& caps) {
    constexpr Rect kDisplayA{0, 0, 1920, 1080};
    constexpr Rect kDisplayB{1920, 0, 1280, 720};
    Rect currentDisplay = kDisplayA;

    Harness h(window, caps);
    h.wc.setScreenBoundsProvider([&currentDisplay] { return currentDisplay; });
    h.wc.setUserRectScreenProvider(
        [&currentDisplay](const Rect&) { return currentDisplay; });
    CHECK(h.init());
    h.showAndSettle();

    h.wc.setUserRect(Rect{100, 100, 500, 300});
    h.wc.show();  // pins the current display in the controller
    currentDisplay = kDisplayB;
    h.wc.setUserRect(Rect{2000, 100, 1500, 900});
    // kDisplayB is 1280x720 with 16 px padding: usable size is 1248x688.
    CHECK(h.wc.rect() == (Rect{2000, 100, 1248, 688}));
}

// A display switch at the same raster scale still refreshes the controller's
// usable bounds and zoom target without waiting for a toggle; the adapter
// pushes the new geometry immediately.
void testRefreshDisplayUpdatesVisibleBoundsAndZoom(SDL_Window* window,
                                                    const Capabilities& caps) {
    constexpr Rect kDisplayA{0, 0, 1920, 1080};
    constexpr Rect kDisplayB{1920, 0, 1280, 720};
    Rect currentDisplay = kDisplayA;

    Harness h(window, caps);
    h.wc.setScreenBoundsProvider([&currentDisplay] { return currentDisplay; });
    h.wc.setUserRectScreenProvider(
        [&currentDisplay](const Rect&) { return currentDisplay; });
    CHECK(h.init());
    h.showAndSettle();
    CHECK(h.wc.rect() == kTarget);

    currentDisplay = kDisplayB;
    h.wc.refreshScreenBounds();
    CHECK(h.wc.rect() == (Rect{2080, 8, 960, 480}));
    if (h.caps.size) {
        int w = 0;
        int hgt = 0;
        CHECK(SDL_GetWindowSize(window, &w, &hgt));
        CHECK(w == 960);
        CHECK(hgt == 480);
    }

    CHECK(h.wc.toggleZoom());
    CHECK(h.wc.zoomed());
    CHECK(h.wc.rect() == kDisplayB);

    // The display is removed/replaced while zoomed: the zoom follows the new
    // usable area instead of staying at the old display's rect.
    currentDisplay = kDisplayA;
    h.wc.refreshScreenBounds();
    CHECK(h.wc.zoomed());
    CHECK(h.wc.rect() == kDisplayA);
    if (h.caps.size) {
        int w = 0;
        int hgt = 0;
        CHECK(SDL_GetWindowSize(window, &w, &hgt));
        CHECK(w == kDisplayA.w);
        CHECK(hgt == kDisplayA.h);
    }
    if (h.caps.position) {
        int x = 0;
        int y = 0;
        CHECK(SDL_GetWindowPosition(window, &x, &y));
        CHECK(x == kDisplayA.x);
        CHECK(y == kDisplayA.y);
    }
}

// A visible pinned window re-clamps its size when the pin's display resolves
// to a smaller usable area, and the adapter pushes that size.
void testRefreshPinnedBoundsClampsVisibleWindow(SDL_Window* window,
                                                 const Capabilities& caps) {
    constexpr Rect kDisplayA{0, 0, 1920, 1080};
    constexpr Rect kDisplayB{0, 0, 1280, 720};
    Rect currentDisplay = kDisplayA;

    Harness h(window, caps);
    h.wc.setScreenBoundsProvider([&currentDisplay] { return currentDisplay; });
    h.wc.setUserRectScreenProvider(
        [&currentDisplay](const Rect&) { return currentDisplay; });
    CHECK(h.init());
    h.showAndSettle();

    h.wc.setUserRect(Rect{100, 200, 1700, 800});
    CHECK(h.wc.rect() == (Rect{100, 200, 1700, 800}));

    currentDisplay = kDisplayB;
    h.wc.refreshScreenBounds();
    h.wc.refreshPinnedScreenBounds();
    // 1280x720 with 16 px padding; the absolute origin is kept.
    CHECK(h.wc.rect() == (Rect{100, 200, 1248, 688}));
    if (h.caps.size) {
        int w = 0;
        int hgt = 0;
        CHECK(SDL_GetWindowSize(window, &w, &hgt));
        CHECK(w == 1248);
        CHECK(hgt == 688);
    }
}

// The runtime icon lookup checks the build tree, the install prefix, and the
// XDG data directories in a fixed order; almost all installs use the
// executable-relative or hicolor path.
void testWindowIconResolution() {
    const auto candidates = windowIconCandidates(
        "/opt/popterm/bin/", "/home/user/.local/share",
        "/usr/local/share:/usr/share", "/tmp/custom.png");
    CHECK(candidates.size() == 6u);
    if (candidates.size() == 6u) {
        CHECK(candidates[0] == "/tmp/custom.png");
        CHECK(candidates[1] == "/opt/popterm/bin/popterm.png");
        CHECK(candidates[2] ==
              "/opt/popterm/bin/../share/icons/hicolor/256x256/apps/"
              "popterm.png");
        CHECK(candidates[3] ==
              "/home/user/.local/share/icons/hicolor/256x256/apps/"
              "popterm.png");
        CHECK(candidates[4] ==
              "/usr/local/share/icons/hicolor/256x256/apps/popterm.png");
        CHECK(candidates[5] ==
              "/usr/share/icons/hicolor/256x256/apps/popterm.png");
    }

    // Empty XDG_DATA_DIRS entries are skipped.
    const auto sparse =
        windowIconCandidates("/bin/", "", "::/opt/share:");
    CHECK(sparse.size() == 3u);
    if (sparse.size() == 3u) {
        CHECK(sparse[2] ==
              "/opt/share/icons/hicolor/256x256/apps/popterm.png");
    }

    // A missing asset resolves to an empty path rather than a bogus file.
    CHECK(findWindowIconPath("/nonexistent/base/", "/nonexistent/home",
                             "/nonexistent/share") == "");
    CHECK(findWindowIconPath("/nonexistent/base/", "", "",
                             POPTERM_TEST_ICON_PATH) ==
          POPTERM_TEST_ICON_PATH);
}

// A missing or malformed icon asset and a backend that rejects window icons
// must both return false without crashing; the window keeps working.
void testWindowIconMissingAndUnsupported(SDL_Window* window) {
    CHECK(!applyWindowIcon(nullptr, POPTERM_TEST_ICON_PATH));
    CHECK(!applyWindowIcon(window, "/tmp/popterm-missing-icon-asset.png"));
    CHECK(!applyWindowIcon(window, "/tmp/popterm-missing-icon-asset.png"));

    SDL_Surface* loaded = SDL_LoadPNG(POPTERM_TEST_ICON_PATH);
    CHECK(loaded != nullptr);
    if (loaded) {
        CHECK(loaded->w == 256);
        CHECK(loaded->h == 256);
        SDL_DestroySurface(loaded);
    }
    // The dummy driver rejects SDL_SetWindowIcon with "not supported", the
    // same graceful false path as Wayland without xdg_toplevel_icon_v1.
    (void)applyWindowIcon(window, POPTERM_TEST_ICON_PATH);
}

void testWindowDisplayUsableBounds(SDL_Window* window) {
    const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    SDL_Rect usable{};
    if (primary != 0 && SDL_GetDisplayUsableBounds(primary, &usable)) {
        const Rect expected{usable.x, usable.y, usable.w, usable.h};
        CHECK(windowDisplayUsableBounds(window) == expected);
        CHECK(windowDisplayUsableBounds(nullptr) == expected);
    } else {
        CHECK(windowDisplayUsableBounds(window) == Rect{});
        CHECK(windowDisplayUsableBounds(nullptr) == Rect{});
    }
}

// The resize floor is recorded as SDL's window minimum and grows a window that
// is already below it. Enforcing later user resizes is the platform's job; the
// dummy driver may or may not clamp them, so this test only checks the record.
void testMinimumContentSize(SDL_Window* window, const Capabilities& caps) {
    int probedW = 0;
    int probedH = 0;
    const bool supported =
        SDL_SetWindowMinimumSize(window, 123, 45) &&
        SDL_GetWindowMinimumSize(window, &probedW, &probedH) &&
        probedW == 123 && probedH == 45;
    SDL_SetWindowMinimumSize(window, 1, 1);
    if (!supported) {
        std::printf(
            "note: dummy driver does not honour window minimum size\n");
        return;
    }

    CHECK(WindowController::enforceMinimumContentSize(window, 200, 100));
    if (SDL_GetWindowMinimumSize(window, &probedW, &probedH)) {
        CHECK(probedW == 200);
        CHECK(probedH == 100);
    }

    if (caps.size) {
        CHECK(SDL_SetWindowSize(window, 100, 50));
        CHECK(WindowController::enforceMinimumContentSize(window, 200, 100));
        int w = 0;
        int hgt = 0;
        CHECK(SDL_GetWindowSize(window, &w, &hgt));
        CHECK(w == 200);
        CHECK(hgt == 100);
    }
    SDL_SetWindowMinimumSize(window, 1, 1);
}

void testRequestShowDefersUntilContentReady(SDL_Window* window,
                                            const Capabilities& caps) {
    {
        Harness h(window, caps);
        CHECK(h.init());

        // No content yet: the show is queued, the window stays unmapped.
        h.wc.requestShow(false);
        CHECK(h.wc.visibility() == Visibility::Hidden);
        CHECK(!h.wc.isAnimating());
        CHECK(sdlHidden(window));

        // First output arrives: the queued show starts and settles.
        h.wc.tick(SDL_GetTicks(), true);
        CHECK(h.wc.isVisible());
        CHECK(h.shown == 1);
    }
    {
        // A second toggle while the show is queued means "now", not a second
        // toggle back to hidden.
        Harness h(window, caps);
        CHECK(h.init());

        h.wc.requestShow(false);
        CHECK(h.wc.visibility() == Visibility::Hidden);
        CHECK(!h.wc.toggle(false));
        CHECK(h.wc.visibility() == Visibility::Showing);
        h.wc.tick(SDL_GetTicks(), false);
        CHECK(h.wc.isVisible());
        CHECK(h.shown == 1);
    }
}

void testFocusLossReportsHideDueOnce(SDL_Window* window,
                                     const Capabilities& caps) {
    Harness h(window, caps);
    CHECK(h.init());
    h.showAndSettle();

    const uint64_t now = SDL_GetTicks();
    h.wc.focusLost(now, 100);

    h.wc.tick(now + 99, true);
    CHECK(!h.wc.takeHideDue());
    CHECK(h.wc.isVisible());

    h.wc.tick(now + 100, true);
    CHECK(h.wc.takeHideDue());
    CHECK(!h.wc.takeHideDue());
    // The deadline only reports: App closes settings, then hides the window.
    CHECK(h.wc.isVisible());

    // focusGained disarms a deadline that has not expired yet.
    h.wc.focusLost(now, 50);
    h.wc.focusGained();
    h.wc.tick(now + 1000, true);
    CHECK(!h.wc.takeHideDue());
    CHECK(h.wc.isVisible());
}

void testSetSpecWhileVisibleSnaps(SDL_Window* window,
                                  const Capabilities& caps) {
    Harness h(window, caps);
    CHECK(h.init());
    h.showAndSettle();

    WindowSpec next = makeSpec();
    next.marginPx = 40;
    next.opacity = 0.5f;
    h.wc.setSpec(next);

    CHECK(h.wc.isVisible());  // snapped, not restarted as Showing
    CHECK(h.wc.spec().marginPx == 40);
    CHECK((h.wc.rect() == Rect{480, 40, 960, 480}));
    CHECK(near(h.wc.opacity(), 0.5f));

    if (h.caps.position) {
        int x = 0;
        int y = 0;
        CHECK(SDL_GetWindowPosition(window, &x, &y));
        CHECK(x == 480);
        CHECK(y == 40);
    }
    if (h.caps.opacity) {
        CHECK(near(SDL_GetWindowOpacity(window), 0.5f));
    }
}

// tick() returns the frame it just applied; the renderer reads its reveal and
// contentCover fields for the render-level styles.
void testTickReturnsPresentationFrame(SDL_Window* window,
                                      const Capabilities& caps) {
    Harness h(window, caps);
    CHECK(h.init());

    h.wc.show();
    const PresentationFrame f = h.wc.tick(SDL_GetTicks(), true);
    CHECK(f.mapped);
    CHECK(f.becameVisible);
    CHECK(f.rect == kTarget);
    CHECK(near(f.reveal, 1.0f));
    CHECK(near(f.contentCover, 0.0f));
}

void testShutdownClearsCallbacks(SDL_Window* window,
                                 const Capabilities& caps) {
    Harness h(window, caps);
    CHECK(h.init());
    h.showAndSettle();
    CHECK(h.shown == 1);

    h.wc.shutdown();
    CHECK(h.wc.onShown == nullptr);
    CHECK(h.wc.onHidden == nullptr);
    CHECK(h.wc.visibility() == Visibility::Hidden);
    CHECK(!h.wc.isVisible());
    CHECK(!h.wc.isAnimating());
    CHECK(!h.wc.takeHideDue());

    // Every adapter entry point stays safe after shutdown and none can fire an
    // edge (window_ is null, so tick/show/hide/toggle are no-ops).
    h.wc.show();
    h.wc.requestShow(true);
    h.wc.toggle(true);
    h.wc.hide();
    h.wc.tick(SDL_GetTicks(), true);
    h.wc.focusLost(SDL_GetTicks(), 0);
    h.wc.tick(SDL_GetTicks(), true);
    CHECK(h.wc.visibility() == Visibility::Hidden);
    CHECK(h.shown == 1);
    CHECK(h.hidden == 0);
}

}  // namespace

int main() {
    // The suite must run without a display: select SDL's dummy video driver
    // before SDL_Init. A build without it reports SKIP (77, see
    // tests/CMakeLists.txt) instead of a false pass.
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

    SDL_Window* window = SDL_CreateWindow(
        "popterm-window-tests", 960, 480,
        SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE);
    if (!window) {
        std::printf("skipped: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 77;
    }
    SDL_HideWindow(window);

    const Capabilities caps = probeCapabilities(window);
    if (!caps.size || !caps.position || !caps.opacity) {
        std::printf(
            "note: dummy driver capabilities: size=%d position=%d opacity=%d\n",
            caps.size ? 1 : 0, caps.position ? 1 : 0, caps.opacity ? 1 : 0);
    }

    testInitStartsHidden(window, caps);
    testShowSettlesVisibleOnce(window, caps);
    testHideSettlesHiddenOnce(window, caps);
    testToggleReportsWhetherItHides(window, caps);
    testContentSizeWhileVisibleResizes(window, caps);
    testUserRectAndMoveTo(window, caps);
    testToggleZoomFillsScreenAndRestores(window, caps);
    testToggleZoomFollowsWindowDisplay(window, caps);
    testUserRectClampsToMovedDisplay(window, caps);
    testRefreshDisplayUpdatesVisibleBoundsAndZoom(window, caps);
    testRefreshPinnedBoundsClampsVisibleWindow(window, caps);
    testWindowIconResolution();
    testWindowIconMissingAndUnsupported(window);
    testWindowDisplayUsableBounds(window);
    testMinimumContentSize(window, caps);
    testRequestShowDefersUntilContentReady(window, caps);
    testFocusLossReportsHideDueOnce(window, caps);
    testSetSpecWhileVisibleSnaps(window, caps);
    testTickReturnsPresentationFrame(window, caps);
    testShutdownClearsCallbacks(window, caps);

    SDL_DestroyWindow(window);
    SDL_Quit();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
