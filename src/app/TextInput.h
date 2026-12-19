// IME / SDL text-input state shared by the app shell and its tests.
//
// SDL's text input is a window-level flag with no reliable cross-platform
// "reset composition" call: SDL_ClearComposition is a no-op on Wayland, and
// SDL_StartTextInput returns early when input is already active. On Wayland
// the effective cancel/rebuild path is SDL_StopTextInput followed by
// SDL_StartTextInput: stop sends zwp_text_input_v3.disable+commit, start sends
// enable+state and resets XKB compose.
//
// This helper owns the local preedit, the stale-event barrier, the active
// state reconciliation and the cached candidate-window rectangle. Every SDL
// call is injected so tests can drive pane/tab/search/hide/focus transitions
// without a window or compositor.
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace pt {

struct TextInputRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    bool operator==(const TextInputRect&) const = default;
};

// Actionable message for a failed SDL_StartTextInput(). On Wayland the usual
// cause is a compositor without zwp_text_input_v3; the message names the
// protocol requirement and the X11/XIM fallback.
std::string textInputFailureMessage(bool wayland, std::string_view sdlError);

class TextInputState {
public:
    struct Backend {
        // SDL_TextInputActive(window).
        std::function<bool()> isActive;
        // SDL_StartTextInput(window); false on failure.
        std::function<bool()> start;
        // SDL_StopTextInput(window); false on failure.
        std::function<bool()> stop;
        // SDL_SetTextInputArea(window, rect or nullptr, 0).
        std::function<void(const TextInputRect*)> setArea;
        // Logs the one-time actionable start failure.
        std::function<void(std::string_view)> warn;
        // Builds that message from SDL_GetError() and the current platform.
        std::function<std::string()> failureMessage;
    };

    explicit TextInputState(Backend backend);

    TextInputState(const TextInputState&) = delete;
    TextInputState& operator=(const TextInputState&) = delete;

    // Reconciles SDL text input with the desired state. When false, stops an
    // active input; when true, starts it if inactive. Does not arm the
    // stale-event barrier (focus loss/hide/context switches use resetContext).
    void sync(bool shouldBeActive);

    // Cancels the current IME context: clears local preedit, arms the
    // stale-event barrier at `nowNs` so queued SDL_EVENT_TEXT_EDITING/
    // TEXT_INPUT from the old context are dropped, forces Stop+Start when the
    // new context should own text input (or only Stop otherwise), and clears
    // the candidate area so the next updateArea resends the new cursor rect.
    void resetContext(bool shouldBeActive, uint64_t nowNs);

    // Preedit state from SDL_EVENT_TEXT_EDITING. setPreedit returns true when
    // the text changed.
    bool setPreedit(std::string_view text);
    void clearPreedit();
    bool preeditActive() const { return !preedit_.empty(); }
    std::string_view preedit() const { return preedit_; }

    // True when a queued text event timestamp belongs to the current context.
    // Events timestamped at or before the last resetContext() barrier are
    // stale and must not reach a new pane/tab/search field.
    bool acceptsTextEvent(uint64_t timestampNs) const;

    // Candidate-window rectangle; identical consecutive states are skipped.
    // Passing null clears the area. invalidateArea() forces the next call to
    // resend even when the rect did not change.
    void updateArea(const TextInputRect* rect);
    void invalidateArea();

    bool warnedStartFailure() const { return warnedStartFailure_; }

private:
    bool active() const;
    void startNow();
    void clearAreaForReset();

    Backend backend_;
    std::string preedit_;
    bool areaKnown_ = false;
    std::optional<TextInputRect> area_;
    bool warnedStartFailure_ = false;
    // SDL_StartTextInput failures are treated as a missing platform protocol
    // (e.g. Wayland without zwp_text_input_v3): warn once and stop retrying
    // every focus/frame.
    bool startFailed_ = false;
    std::optional<uint64_t> staleBarrierNs_;
};

}  // namespace pt
