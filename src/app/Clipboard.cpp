#include "app/Clipboard.h"

#include <utility>

namespace pt {

SystemClipboard::SystemClipboard(ClipboardBackend backend)
    : backend_(std::move(backend)) {}

bool SystemClipboard::primaryAvailable() const {
    return backend_.primaryAvailable && backend_.primaryAvailable();
}

void SystemClipboard::write(VTermEngine::ClipboardTarget target,
                            std::string_view text) {
    if (target == VTermEngine::ClipboardTarget::Primary &&
        primaryAvailable()) {
        // A real primary exists: keep the write there, not in the clipboard.
        // If SDL refuses it, still deliver the text through the clipboard
        // rather than dropping it.
        if (backend_.setPrimary && backend_.setPrimary(text)) return;
    }
    if (backend_.setClipboard) (void)backend_.setClipboard(text);
}

std::string SystemClipboard::read(
    VTermEngine::ClipboardTarget target) const {
    if (target == VTermEngine::ClipboardTarget::Primary &&
        primaryAvailable()) {
        if (backend_.getPrimary) {
            std::string primary = backend_.getPrimary();
            if (!primary.empty()) return primary;
        }
        // An empty primary (no selection owner yet) falls through to the
        // ordinary clipboard, preserving middle-click paste expectations.
    }
    if (backend_.getClipboard) return backend_.getClipboard();
    return {};
}

VTermEngine::ClipboardWriteFn SystemClipboard::writer() {
    return [this](VTermEngine::ClipboardTarget target, std::string_view text) {
        write(target, text);
    };
}

VTermEngine::ClipboardReadFn SystemClipboard::reader() const {
    return [this](VTermEngine::ClipboardTarget target) {
        return read(target);
    };
}

}  // namespace pt
