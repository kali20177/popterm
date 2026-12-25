// Shared update check used by --check-update and the resident instance.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "app/Config.h"
#include "app/UpdateManifest.h"
#include "core/Result.h"
#include "platform/HttpClient.h"

namespace pt {

inline constexpr const char* kDefaultUpdateManifestUrl =
    "https://github.com/kali20177/popterm/releases/latest/download/update.json";
inline constexpr std::size_t kMaxUpdateManifestBytes = 1024 * 1024;
inline constexpr int kUpdateManifestTimeoutMs = 15000;

struct UpdateCheckResult {
    std::string currentVersion;
    std::string latestVersion;
    std::string pageUrl;
    std::string notes;
    bool updateAvailable = false;
    UpdateManifest manifest;
};

// Uses `[update] url` when set, otherwise the built-in GitHub Release address.
// A non-empty override that is not https:// is an error.
Result<std::string> resolveUpdateManifestUrl(const Config& config);

// Fetches and parses the manifest, then compares its version with
// `currentVersion`. The URL must be https://.
Result<UpdateCheckResult> checkForUpdates(std::string_view currentVersion,
                                          std::string_view manifestUrl,
                                          HttpClient& http);

// Human-readable --check-update output, one line per field, ending in '\n'.
std::string formatUpdateCheckOutput(const UpdateCheckResult& result);

}  // namespace pt
