#include "app/UpdateCheck.h"

#include <string>
#include <string_view>

#include "app/UpdateManifest.h"
#include "core/HttpUrl.h"
#include "core/Semver.h"

namespace pt {

Result<std::string> resolveUpdateManifestUrl(const Config& config) {
    if (config.updateUrl.empty()) return std::string(kDefaultUpdateManifestUrl);
    if (!isHttpsUrl(config.updateUrl)) {
        return fail("update.url must use https://");
    }
    return config.updateUrl;
}

Result<UpdateCheckResult> checkForUpdates(std::string_view currentVersion,
                                          std::string_view manifestUrl,
                                          HttpClient& http) {
    if (!isHttpsUrl(manifestUrl)) {
        return fail("manifest URL must use https://");
    }
    auto fetched = http.get(manifestUrl, kMaxUpdateManifestBytes,
                            kUpdateManifestTimeoutMs);
    if (!fetched) return fail(fetched.error().message);
    auto manifest = parseUpdateManifest(*fetched);
    if (!manifest) return fail(manifest.error().message);

    UpdateCheckResult result;
    result.currentVersion = std::string(currentVersion);
    result.latestVersion = manifest->version;
    result.pageUrl = manifest->page;
    result.notes = manifest->notes;
    result.updateAvailable =
        isNewerVersion(manifest->version, currentVersion);
    result.manifest = std::move(*manifest);
    return result;
}

std::string formatUpdateCheckOutput(const UpdateCheckResult& result) {
    std::string out;
    out += "popterm " + result.currentVersion + "\n";
    out += "latest " + result.latestVersion + "\n";
    if (result.updateAvailable) {
        out += "update available: " + result.pageUrl + "\n";
    } else {
        out += "up to date\n";
    }
    return out;
}

}  // namespace pt
