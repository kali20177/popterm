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

// Owned pair for messages built at runtime (for example with an exit status
// or OS error appended).
struct UpdateLocalizedText {
    std::string en;
    std::string zh;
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

// Service/UI error copy. Dynamic details (OS error text, HTTP reason, apt
// exit status) are appended to these localized prefixes by the service.
inline constexpr UpdateBilingualText kUpdateErrorStartCheck{
    "Cannot start update check: ", "无法启动更新检查："};
inline constexpr UpdateBilingualText kUpdateErrorStartInstall{
    "Cannot start update install: ", "无法启动更新安装："};
inline constexpr UpdateBilingualText kUpdateErrorCacheDir{
    "Cannot create update cache directory: ", "无法创建更新缓存目录："};
inline constexpr UpdateBilingualText kUpdateErrorDownloadFailed{
    "Download failed: ", "下载失败："};
inline constexpr UpdateBilingualText kUpdateErrorStoreFile{
    "Cannot store downloaded file: ", "无法保存下载文件："};
inline constexpr UpdateBilingualText kUpdateErrorSizeMismatch{
    "Downloaded file size does not match the manifest",
    "下载文件大小与清单不一致"};
inline constexpr UpdateBilingualText kUpdateErrorReadDownloaded{
    "Cannot read downloaded file for verification",
    "无法读取下载文件进行校验"};
inline constexpr UpdateBilingualText kUpdateErrorSha256{
    "Downloaded file failed sha256 verification",
    "下载文件未通过 sha256 校验"};
inline constexpr UpdateBilingualText kUpdateErrorPkexecStart{
    "pkexec could not be started", "无法启动 pkexec"};
inline constexpr UpdateBilingualText kUpdateErrorPkexecCancelled{
    "pkexec authorization was cancelled or unavailable",
    "pkexec 授权已取消或不可用"};
inline constexpr UpdateBilingualText kUpdateErrorPkexecNotFound{
    "pkexec or apt-get was not found", "未找到 pkexec 或 apt-get"};
inline constexpr UpdateBilingualText kUpdateErrorAptExited{
    "apt-get exited with status ", "apt-get 退出状态为 "};
inline constexpr UpdateBilingualText kUpdateErrorRestart{
    "Installed, but could not restart; run popterm --restart",
    "已安装，但无法重启；请运行 popterm --restart"};
inline constexpr UpdateBilingualText kUpdateErrorOpenPage{
    "Could not open the release page.", "无法打开发布页。"};

// Every fixed error string, for the settings panel's glyph coverage set.
inline constexpr UpdateBilingualText kUpdateErrorTexts[] = {
    kUpdateErrorStartCheck,      kUpdateErrorStartInstall,
    kUpdateErrorCacheDir,        kUpdateErrorDownloadFailed,
    kUpdateErrorStoreFile,       kUpdateErrorSizeMismatch,
    kUpdateErrorReadDownloaded,  kUpdateErrorSha256,
    kUpdateErrorPkexecStart,     kUpdateErrorPkexecCancelled,
    kUpdateErrorPkexecNotFound,  kUpdateErrorAptExited,
    kUpdateErrorRestart,         kUpdateErrorOpenPage,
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
    // Localized user-facing failure text. Check failures carry the raw
    // transport/manifest reason in both slots; install/service failures use
    // distinct translations.
    UpdateLocalizedText error;
    // Set when the last "Open release page" action failed, cleared on success.
    bool pageOpenFailed = false;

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
