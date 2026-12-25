// Persisted update-check state (last successful check and known result).
#pragma once

#include <cstdint>
#include <string>

#include "core/Result.h"

namespace pt {

struct UpdateState {
    std::int64_t lastSuccessMs = 0;
    std::string latestVersion;
    std::string pageUrl;
    std::string notes;
    // Selected Linux package for the last known update, when one was
    // available; lets a restarted resident install without re-fetching first.
    std::string assetName;
    std::string assetUrl;
    std::string assetSha256;
    long long assetSize = 0;
};

// Linux: $XDG_STATE_HOME/popterm/update-state (default
// ~/.local/state/popterm/update-state); macOS: ~/Library/Application
// Support/popterm/update-state.
std::string defaultUpdateStatePath();

// Linux: $XDG_CACHE_HOME/popterm/update (default ~/.cache/popterm/update);
// macOS: ~/Library/Caches/popterm/update.
std::string defaultUpdateCacheDir();

// Missing file returns an empty state. Unreadable or malformed files fail.
Result<UpdateState> loadUpdateState(const std::string& path);

// Writes atomically (temp file + rename), creating parent directories.
Result<void> saveUpdateState(const std::string& path, const UpdateState& state);

}  // namespace pt
