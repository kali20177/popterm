#include "app/TextInput.h"

#include <utility>

namespace pt {

std::string textInputFailureMessage(bool wayland, std::string_view sdlError) {
    std::string message = "text input unavailable";
    if (!sdlError.empty()) {
        message += " (";
        message += sdlError;
        message += ")";
    }
    if (wayland) {
        message += ": the compositor must support zwp_text_input_v3 for IME; "
                   "use a compositor with text-input-v3 support, or set "
                   "POPTERM_XWAYLAND=1 to fall back to X11/XIM";
    } else {
        message += ": SDL could not enable text input; check the platform "
                   "input method configuration";
    }
    return message;
}

TextInputState::TextInputState(Backend backend)
    : backend_(std::move(backend)) {}

bool TextInputState::active() const {
    return backend_.isActive && backend_.isActive();
}

void TextInputState::startNow() {
    if (!backend_.start || startFailed_) return;
    if (backend_.start()) return;
    startFailed_ = true;
    if (warnedStartFailure_) return;
    warnedStartFailure_ = true;
    std::string message;
    if (backend_.failureMessage) message = backend_.failureMessage();
    if (message.empty()) {
        message = "text input unavailable; check the platform input method "
                  "configuration";
    }
    if (backend_.warn) backend_.warn(message);
}

void TextInputState::sync(bool shouldBeActive) {
    if (shouldBeActive) {
        if (!active()) startNow();
        return;
    }
    if (active()) {
        if (backend_.stop) (void)backend_.stop();
        clearAreaForReset();
    }
}

void TextInputState::resetContext(bool shouldBeActive, uint64_t nowNs) {
    clearPreedit();
    if (!staleBarrierNs_ || nowNs > *staleBarrierNs_) {
        staleBarrierNs_ = nowNs;
    }
    if (active()) {
        if (backend_.stop) (void)backend_.stop();
    }
    // Stop and Start must actually toggle: SDL_StopTextInput sends Wayland
    // disable+commit, then SDL_StartTextInput sends enable+state and resets
    // XKB compose. Calling Start without the preceding Stop would be a no-op.
    clearAreaForReset();
    if (shouldBeActive) startNow();
}

bool TextInputState::setPreedit(std::string_view text) {
    if (preedit_.size() == text.size() &&
        preedit_.compare(0, preedit_.size(), text) == 0) {
        return false;
    }
    preedit_.assign(text);
    return true;
}

void TextInputState::clearPreedit() {
    if (preedit_.empty()) return;
    preedit_.clear();
}

bool TextInputState::acceptsTextEvent(uint64_t timestampNs) const {
    return !staleBarrierNs_ || timestampNs > *staleBarrierNs_;
}

void TextInputState::updateArea(const TextInputRect* rect) {
    std::optional<TextInputRect> next;
    if (rect) next = *rect;
    if (areaKnown_ && area_ == next) return;
    areaKnown_ = true;
    area_ = next;
    if (backend_.setArea) backend_.setArea(rect);
}

void TextInputState::invalidateArea() {
    areaKnown_ = false;
    area_.reset();
}

void TextInputState::clearAreaForReset() {
    if (areaKnown_ && area_.has_value() && backend_.setArea) {
        backend_.setArea(nullptr);
    }
    // Mark the area as cleared: the next show sends the new cursor rect even
    // if it is the same rectangle as before the reset.
    areaKnown_ = true;
    area_.reset();
}

}  // namespace pt
