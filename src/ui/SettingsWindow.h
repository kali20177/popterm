// In-window settings panel, built with Dear ImGui.
//
// ImGui is initialised lazily the first time the panel opens, so the resident
// terminal's cold start never touches it. The app calls shutdown() when the
// panel closes, releasing the (CJK-sized) font atlas; the next open builds a
// fresh context. The panel edits a Config draft and reports each committed
// edit; the app validates, persists and applies it immediately. Closing the
// panel never reverts anything.
#pragma once

#include <memory>
#include <string>

#include <SDL3/SDL_events.h>

#include "app/Config.h"
#include "core/Result.h"

struct SDL_Window;
struct SDL_Renderer;

namespace pt {

class SettingsWindow {
public:
    // One frame's user actions. `changed` means the draft was edited and is
    // ready to validate/save/apply; `close` means the panel should be closed.
    struct FrameResult {
        bool changed = false;
        bool close = false;
    };

    SettingsWindow();
    ~SettingsWindow();

    SettingsWindow(const SettingsWindow&) = delete;
    SettingsWindow& operator=(const SettingsWindow&) = delete;

    // Lazily creates the ImGui context. Safe to call repeatedly.
    Result<void> init(SDL_Window* window, SDL_Renderer* renderer,
                      const Config& cfg);
    void shutdown();
    bool ready() const;

    // Starts an editing session: seeds the text buffers from `cfg`.
    void open(const Config& cfg);

    // Builds the UI and renders it on top of the last terminal frame.
    FrameResult frame(Config* draft, const std::string& configPath);

    void processEvent(const SDL_Event& event);

    void setStatus(std::string text);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
