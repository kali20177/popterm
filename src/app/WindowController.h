// Window placement + show/hide animation.
//
// Owns the visibility state machine and drives SDL window geometry/opacity.
// Adding a placement mode is: extend PlacementMode + Transition.h tables, no
// changes to the event loop.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "core/Transition.h"
#include "core/Types.h"

struct SDL_Window;

namespace pt {

enum class Visibility { Hidden, Showing, Visible, Hiding };

struct WindowSpec {
    PlacementMode placement = PlacementMode::DropDownTop;
    int widthPx = 960;
    int heightPx = 480;
    int marginPx = 10;        // distance from the screen edge for drop-down
    int screenPaddingPx = 16; // keep some breathing room from screen edges
    bool alwaysOnTop = true;
    float opacity = 1.0f;
    int cornerRadiusPx = 0;   // macOS only; 0 = square corners
    bool shadow = false;      // macOS only
    AnimationSpec animation{};
};

class WindowController {
public:
    WindowController();
    ~WindowController();

    bool init(SDL_Window* window, const WindowSpec& spec);
    void shutdown();

    void setSpec(const WindowSpec& spec);
    const WindowSpec& spec() const;

    // The active screen's usable area (excludes menu bar / taskbar / dock).
    void setScreenBoundsProvider(std::function<Rect()> provider);

    // Content size derived from the renderer metrics.
    void setContentSize(int w, int h);
    int contentWidth() const;
    int contentHeight() const;

    void toggle();
    void show();
    void hide();

    // Advance animation. Call once per frame with SDL_GetTicks().
    void tick(uint64_t nowMs);

    Visibility visibility() const { return state_; }
    bool isVisible() const { return state_ == Visibility::Visible; }
    bool isAnimating() const {
        return state_ == Visibility::Showing || state_ == Visibility::Hiding;
    }

    Rect rect() const { return current_.rect; }
    float opacity() const { return current_.opacity; }

    // Called after the hide animation finished (window already hidden).
    std::function<void()> onHidden;
    // Called when the window becomes visible enough to render.
    std::function<void()> onShown;

private:
    void startShow(uint64_t nowMs);
    void startHide(uint64_t nowMs);
    void applyWindowState();

    SDL_Window* window_ = nullptr;
    WindowSpec spec_{};
    std::function<Rect()> screenBounds_;
    Visibility state_ = Visibility::Hidden;
    Transition transition_{};
    TransitionEnds current_{};
    uint64_t nowMs_ = 0;
    int contentW_ = 960;
    int contentH_ = 480;
    bool appliedVisible_ = false;
};

}  // namespace pt
