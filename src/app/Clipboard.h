// System clipboard policy shared by OSC 52, middle-click paste and
// copy_on_select.
//
// The platform operations are injected so tests can exercise the fallback
// rules without SDL. SDL's primary selection API keeps an in-process string
// when the platform has no primary selection, so the policy must ask whether
// the backend really has one instead of treating a write as success.
#pragma once

#include <functional>
#include <string>
#include <string_view>

#include "term/VTermEngine.h"

namespace pt {

// OS-facing clipboard primitives. `get*` return an empty string when there is
// no usable text; SDL also returns a non-null empty string on failure, which
// the policy treats the same as an empty selection.
struct ClipboardBackend {
    std::function<bool(std::string_view)> setClipboard;
    std::function<std::string()> getClipboard;
    std::function<bool(std::string_view)> setPrimary;
    std::function<std::string()> getPrimary;
    std::function<bool()> primaryAvailable;
};

// Policy:
// - Primary when the backend has a real primary selection: write only the
//   primary (falling back to the clipboard if SDL refuses), read the primary
//   and fall back to the clipboard when it is empty.
// - Primary without support (macOS, native Wayland without
//   zwp_primary_selection_device_manager_v1, headless): read and write the
//   ordinary clipboard directly, never caching an in-process fake primary.
// - Clipboard targets always use the ordinary clipboard.
class SystemClipboard {
public:
    explicit SystemClipboard(ClipboardBackend backend);

    SystemClipboard(const SystemClipboard&) = delete;
    SystemClipboard& operator=(const SystemClipboard&) = delete;

    bool primaryAvailable() const;
    void write(VTermEngine::ClipboardTarget target, std::string_view text);
    std::string read(VTermEngine::ClipboardTarget target) const;

    // Hooks for VTermEngine::setClipboardHooks(). The returned functions bind
    // this service, which must outlive the engine.
    VTermEngine::ClipboardWriteFn writer();
    VTermEngine::ClipboardReadFn reader() const;

private:
    ClipboardBackend backend_;
};

}  // namespace pt
