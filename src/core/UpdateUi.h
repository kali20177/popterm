// View state shared between the update service and the settings panel.
// Lives in core so popterm_ui can consume it without depending on popterm_app.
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

struct UpdateBilingualText {
    const char* en = "";
    const char* zh = "";
};

inline constexpr UpdateBilingualText kUpdateReasonNeedDeb{
    "In-app installation requires a deb-installed popterm.",
    "应用内安装需要 popterm 是通过 deb 包安装的。"};
inline constexpr UpdateBilingualText kUpdateReasonUbuntuOnly{
    "In-app installation supports Ubuntu 22.04, 24.04 and 26.04 only.",
    "应用内安装仅支持 Ubuntu 22.04、24.04 和 26.04。"};
inline constexpr UpdateBilingualText kUpdateReasonAmd64Only{
    "In-app installation supports amd64 only.",
    "应用内安装仅支持 amd64 架构。"};
inline constexpr UpdateBilingualText kUpdateReasonNoPackage{
    "The release manifest has no package for this system.",
    "发布清单中没有适用于当前系统的安装包。"};
inline constexpr UpdateBilingualText kUpdateReasonBlockedFallback{
    "In-app installation is not available for this installation.",
    "当前安装暂不支持应用内安装。"};

// Every blocked-reason string, for the settings panel's glyph coverage set.
inline constexpr UpdateBilingualText kUpdateReasonTexts[] = {
    kUpdateReasonNeedDeb,
    kUpdateReasonUbuntuOnly,
    kUpdateReasonAmd64Only,
    kUpdateReasonNoPackage,
    kUpdateReasonBlockedFallback,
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
    UpdateBilingualText installBlockedReason{};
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
