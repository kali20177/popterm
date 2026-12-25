// View state shared between the update service and the settings panel.
// Header-only so popterm_ui can consume it without depending on popterm_app.
#pragma once

#include <cstdint>
#include <string>

namespace pt {

enum class UpdatePhase {
    Idle,
    UpToDate,
    Available,
    CheckFailed,
    Downloading,
    Verifying,
    Installing,
    InstallFailed,
};

enum class UpdateInstallUi {
    Hidden,     // macOS: never show an install entry
    Available,  // Linux: install button is usable
    Blocked,    // Linux: install entry replaced by a localized reason
};

struct UpdateUiState {
    std::string currentVersion;
    bool checking = false;
    UpdatePhase phase = UpdatePhase::Idle;
    bool hasLastChecked = false;
    std::int64_t lastCheckedMs = 0;
    std::string latestVersion;
    std::string pageUrl;
    std::string notes;
    std::string error;

    UpdateInstallUi installUi = UpdateInstallUi::Hidden;
    std::string installBlockedReasonEn;
    std::string installBlockedReasonZh;
    long long downloadReceived = 0;
    long long downloadTotal = 0;
    std::string installDebPath;
    std::string installCommand;
};

enum class UpdateAction {
    None,
    Check,
    OpenPage,
    DownloadInstall,
};

}  // namespace pt
