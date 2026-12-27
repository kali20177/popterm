// Dedicated settings window hosting the Dear ImGui panel.
//
// The panel owns a normal top-level window instead of floating inside the
// terminal popup: the terminal may be much smaller than the panel, and a
// panel clamped to the terminal's viewport was both clipped and confined to
// it. With its own window the system title bar moves and resizes it, the
// terminal stays visible behind it for live preview, and neither window's
// size constrains the other.
//
// ImGui is initialised lazily the first time the panel opens, so the resident
// terminal's cold start never touches it. The app calls shutdown() when the
// panel closes, releasing the font atlas and the host window; the
// next open builds a fresh context and a fresh window. The panel edits a
// Config draft and reports each committed edit; the app validates, persists
// and applies it immediately. Closing the panel never reverts anything.
#pragma once

#include <functional>
#include <memory>
#include <string>

#include <SDL3/SDL_events.h>

#include "app/ConfigSchema.h"
#include "app/ShellIntegration.h"
#include "core/Result.h"
#include "core/Types.h"
#include "core/UpdateUi.h"
#include "ui/SettingsCapabilities.h"

struct SDL_Window;
struct SDL_Renderer;

namespace pt {

class SettingsWindow {
public:
    // Rounded corner radius of the borderless panel. The platform window
    // chrome clips the host window at the same radius so the native shadow
    // follows the drawn shape.
    static constexpr int kCornerRadius = 14;

    // One frame's user actions. `changed` means the draft was edited and is
    // ready to validate/save/apply; `close` means the panel should be closed;
    // `updateAction` is a one-shot request from the Updates page.
    struct FrameResult {
        bool changed = false;
        bool close = false;
        UpdateAction updateAction = UpdateAction::None;
        ShellIntegrationAction shellIntegrationAction =
            ShellIntegrationAction::None;
    };

    SettingsWindow();
    ~SettingsWindow();

    SettingsWindow(const SettingsWindow&) = delete;
    SettingsWindow& operator=(const SettingsWindow&) = delete;

    // Creates the host window, its renderer and the ImGui context. The window
    // fits inside `anchorRect` (the popup's resting rect) and is centred on
    // it; its height is capped at 80% of the popup's so the terminal stays
    // visible above and below, unless the usable minimum is bigger.
    // `screenBounds` is the usable area of the anchor's display. Safe to call
    // repeatedly.
    Result<void> init(const Config& cfg, const Rect& screenBounds,
                      const Rect& anchorRect, bool alwaysOnTop);
    void shutdown();
    bool ready() const;

    // The host window, for routing SDL events. Null while closed.
    SDL_Window* window() const;

    // Starts an editing session: seeds the text buffers from `cfg` and opens
    // the panel on `initialTab` (Appearance by default).
    void open(const Config& cfg,
              SettingsTab initialTab = SettingsTab::Appearance);

    // Switches the visible tab of an already-open panel (tray action).
    void selectTab(SettingsTab tab);

    // Rebuilds the ImGui font atlas when the UI font config changed. Call
    // between frames; a no-op when the font path and size are unchanged.
    void reloadFonts(const UiFontSpec& spec);

    // Builds the UI, renders and presents the host window.
    FrameResult frame(Config* draft, const std::string& configPath);

    void processEvent(const SDL_Event& event);

    // Shows the host window; call after init() and open(). The app attempts
    // token activation afterwards; a token for a delayed Wayland toplevel is
    // held until ready, otherwise the app falls back to SDL_RaiseWindow.
    void show();

    void setStatus(std::string text);
    // View state for the Updates page; the panel never performs network or
    // install work itself, it only reports UpdateAction requests.
    void setUpdateState(const UpdateUiState& state);
    // View state for the Terminal page's shell integration card; the panel
    // only reports ShellIntegrationAction requests.
    void setShellIntegrationState(const ShellIntegrationState& state);
    // Platform/renderer capabilities for the rows and the host window. Rows
    // that cannot take effect are disabled or annotated with a localized
    // reason; alwaysOnTop=false also makes creation and setAlwaysOnTop() skip
    // SDL_SetWindowAlwaysOnTop entirely (plain Wayland).
    void setCapabilities(const SettingsCapabilities& capabilities);
    void setAlwaysOnTop(bool onTop);
    // Whether the platform lets the app place its own toplevel (X11/macOS).
    // Plain Wayland decides placement in the compositor, so creation skips
    // the rejected SDL_SetWindowPosition call entirely.
    void setNativePlacementSupported(bool supported);

    // Where a title-area drag goes once it crosses the 4 pt threshold.
    // Application positions the host window directly (X11/macOS); Compositor
    // hands it to xdg_toplevel.move (Wayland); Disabled leaves the panel
    // stationary (Wayland without compositor move).
    enum class WindowDragMode { Disabled, Application, Compositor };
    using WindowMoveCallback = std::function<WindowDragMode(SDL_Window*)>;
    void setWindowMoveCallback(WindowMoveCallback callback);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
