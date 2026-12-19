#pragma once

#include <fmt/format.h>

#include <string>
#include <string_view>
#include <utility>

#include "core/Result.h"

namespace pt {

// Log levels match --log-level / POPTERM_LOG: 0=error 1=warn 2=info 3=debug.
// ERROR is never filtered.
void logSetLevel(int level);

// File sink. An empty path disables it; any other path is opened for append
// (0600, parent directories created) and rotated to "<path>.1" once it grows
// past the size cap. Returns an error message when the file cannot be opened;
// stderr logging keeps working either way.
Result<void> logSetFile(std::string_view path);

// Path currently written to, or "" when the file sink is disabled.
std::string logFile();

// Resolves POPTERM_LOG_FILE, or the platform default when it is unset:
//   macOS: ~/Library/Logs/popterm/popterm.log
//   Linux: ${XDG_STATE_HOME:-~/.local/state}/popterm/popterm.log
// "none" and "0" disable the file sink; a leading "~/" expands HOME.
// Returns "" when logging to a file is disabled or HOME is unavailable.
std::string logResolvePath();

namespace detail {

bool logEnabled(int level) noexcept;
void logEmit(int level, std::string_view message) noexcept;

// Formats only after the level check, so disabled debug lines stay cheap.
// Formatting errors (allocation, a runtime format string) must never take the
// application down: the line is dropped instead.
template <typename... Args>
void logAt(int level, fmt::format_string<Args...> format,
           Args&&... args) noexcept {
    if (!logEnabled(level)) return;
    try {
        logEmit(level, fmt::format(format, std::forward<Args>(args)...));
    } catch (...) {  // NOLINT(bugprone-empty-catch)
    }
}

}  // namespace detail

// The tags are deliberately uppercase inside square brackets. Maple Mono
// (and other fonts with the same calt rules) substitutes "[DEBUG]" etc. with
// a pill glyph only for the exact uppercase spelling; "[info]" stays plain
// text. ANSI color codes wrap the whole tag rather than sit inside it, or the
// substitution stops matching.
template <typename... Args>
void logDebug(fmt::format_string<Args...> format, Args&&... args) noexcept {
    detail::logAt<Args...>(3, format, std::forward<Args>(args)...);
}

template <typename... Args>
void logInfo(fmt::format_string<Args...> format, Args&&... args) noexcept {
    detail::logAt<Args...>(2, format, std::forward<Args>(args)...);
}

template <typename... Args>
void logWarn(fmt::format_string<Args...> format, Args&&... args) noexcept {
    detail::logAt<Args...>(1, format, std::forward<Args>(args)...);
}

template <typename... Args>
void logError(fmt::format_string<Args...> format, Args&&... args) noexcept {
    detail::logAt<Args...>(0, format, std::forward<Args>(args)...);
}

}  // namespace pt
