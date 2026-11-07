// In-window settings panel, built with Dear ImGui.
//
// ImGui is initialised lazily the first time the panel opens, so the resident
// terminal's cold start never touches it. The app calls shutdown() when the
// panel closes, releasing the (CJK-sized) font atlas; the next open builds a
// fresh context. The panel only edits a Config draft; the app decides when to
// apply and persist it.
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
    enum class Action { None, Apply, Cancel };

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

    // Builds the UI, renders it on top of the last terminal frame, and
    // returns the user's choice.
    Action frame(Config* draft, const std::string& configPath);

    void processEvent(const SDL_Event& event);

    void setStatus(std::string text);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
