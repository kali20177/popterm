#include "app/UpdateService.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>

#include "app/UpdateCheck.h"
#include "app/UpdateHost.h"
#include "app/UpdateState.h"
#include "core/Log.h"
#include "core/Semver.h"
#include "core/Sha256.h"

namespace pt {

struct UpdateCheckOutcome {
    bool ok = false;
    UpdateCheckResult result;
    std::string error;
};

struct UpdateService::Shared {
    std::mutex mutex;
    bool abandoned = false;
    bool resultReady = false;
    UpdateCheckOutcome outcome;
    std::unique_ptr<UpdateHost> host;
    std::function<void()> wake;

    UpdatePhase installPhase = UpdatePhase::Downloading;
    long long downloadReceived = 0;
    long long downloadTotal = 0;
    bool installProgressDirty = false;
    bool installDone = false;
    bool installSuccess = false;
    std::string installError;
    std::string installDebPath;
    std::string installCommand;
};

namespace {

constexpr std::int64_t kDayMs = 24 * 60 * 60 * 1000LL;
constexpr std::int64_t kFirstCheckDelayMs = 30 * 1000LL;
constexpr std::int64_t kRetryBaseMs = 30 * 60 * 1000LL;
constexpr int kMaxFailureShift = 6;  // 30 min << 6 = 32 h -> capped at 24 h
constexpr int kDownloadTimeoutMs = 120000;

constexpr const char* kNeedDebEn =
    "In-app installation requires a deb-installed popterm.";
constexpr const char* kNeedDebZh =
    "应用内安装需要 popterm 是通过 deb 包安装的。";
constexpr const char* kUbuntuOnlyEn =
    "In-app installation supports Ubuntu 22.04, 24.04 and 26.04 only.";
constexpr const char* kUbuntuOnlyZh =
    "应用内安装仅支持 Ubuntu 22.04、24.04 和 26.04。";
constexpr const char* kAmd64OnlyEn = "In-app installation supports amd64 only.";
constexpr const char* kAmd64OnlyZh = "应用内安装仅支持 amd64 架构。";
constexpr const char* kNoPackageEn =
    "The release manifest has no package for this system.";
constexpr const char* kNoPackageZh = "发布清单中没有适用于当前系统的安装包。";

std::string shellQuote(const std::string& value) {
    bool safe = !value.empty();
    for (const char c : value) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '/' || c == '.' || c == '_' ||
              c == '-')) {
            safe = false;
            break;
        }
    }
    if (safe) return value;
    std::string quoted = "'";
    for (const char c : value) {
        if (c == '\'') {
            quoted += "'\\''";
        } else {
            quoted.push_back(c);
        }
    }
    quoted.push_back('\'');
    return quoted;
}

std::string manualInstallCommand(const std::string& debPath) {
    return "sudo apt install " + shellQuote(debPath);
}

void postInstallProgress(const std::shared_ptr<UpdateService::Shared>& shared,
                         UpdatePhase phase, long long received,
                         long long total) {
    std::function<void()> wake;
    {
        std::lock_guard lock(shared->mutex);
        if (shared->abandoned) return;
        shared->installPhase = phase;
        shared->downloadReceived = received;
        shared->downloadTotal = total;
        shared->installProgressDirty = true;
        wake = shared->wake;
    }
    if (wake) wake();
}

void postInstallDone(const std::shared_ptr<UpdateService::Shared>& shared,
                     bool success, std::string error, std::string debPath,
                     std::string command) {
    std::function<void()> wake;
    {
        std::lock_guard lock(shared->mutex);
        if (shared->abandoned) return;
        shared->installDone = true;
        shared->installSuccess = success;
        shared->installError = std::move(error);
        shared->installDebPath = std::move(debPath);
        shared->installCommand = std::move(command);
        wake = shared->wake;
    }
    if (wake) wake();
}

}  // namespace

UpdateService::UpdateService(std::unique_ptr<UpdateHost> host,
                             std::string currentVersion,
                             StateCallback onState)
    : shared_(std::make_shared<Shared>()),
      currentVersion_(std::move(currentVersion)),
      onState_(std::move(onState)) {
    shared_->host = std::move(host);
    state_.currentVersion = currentVersion_;
    if (shared_->host) systemInfo_ = shared_->host->systemInfo();
    const bool supportedUbuntu = systemInfo_.distroId == "ubuntu" &&
                                 (systemInfo_.distroVersion == "22.04" ||
                                  systemInfo_.distroVersion == "24.04" ||
                                  systemInfo_.distroVersion == "26.04");
    if (!systemInfo_.linuxHost) {
        state_.installUi = UpdateInstallUi::Hidden;
    } else if (!systemInfo_.dpkgInstalled) {
        systemBlockReasonEn_ = kNeedDebEn;
        systemBlockReasonZh_ = kNeedDebZh;
    } else if (!supportedUbuntu) {
        systemBlockReasonEn_ = kUbuntuOnlyEn;
        systemBlockReasonZh_ = kUbuntuOnlyZh;
    } else if (systemInfo_.arch != "amd64") {
        systemBlockReasonEn_ = kAmd64OnlyEn;
        systemBlockReasonZh_ = kAmd64OnlyZh;
    } else {
        systemEligible_ = true;
    }

    if (!shared_->host) return;
    auto loaded = loadUpdateState(shared_->host->statePath());
    if (!loaded) {
        logWarn("update: ignoring update state: {}",
                loaded.error().message.c_str());
        recomputeInstallUi();
        return;
    }
    lastSuccessMs_ = loaded->lastSuccessMs;
    state_.latestVersion = loaded->latestVersion;
    state_.pageUrl = loaded->pageUrl;
    state_.notes = loaded->notes;
    assetName_ = loaded->assetName;
    assetUrl_ = loaded->assetUrl;
    assetSha256_ = loaded->assetSha256;
    assetSize_ = loaded->assetSize;
    state_.hasLastChecked = lastSuccessMs_ > 0;
    state_.lastCheckedMs = lastSuccessMs_;
    if (hasKnownUpdate()) {
        state_.phase = UpdatePhase::Available;
    } else if (state_.hasLastChecked) {
        state_.phase = UpdatePhase::UpToDate;
    } else {
        state_.phase = UpdatePhase::Idle;
    }
    recomputeInstallUi();
}

UpdateService::~UpdateService() {
    if (!shared_) return;
    {
        std::lock_guard lock(shared_->mutex);
        shared_->abandoned = true;
        shared_->wake = nullptr;
    }
    shared_.reset();
}

void UpdateService::setWake(std::function<void()> wake) {
    if (!shared_) return;
    std::lock_guard lock(shared_->mutex);
    shared_->wake = std::move(wake);
}

void UpdateService::setConfig(bool autoCheck, std::string manifestUrl) {
    if (manifestUrl.empty()) manifestUrl = kDefaultUpdateManifestUrl;
    autoCheck_ = autoCheck;
    manifestUrl_ = std::move(manifestUrl);
}

void UpdateService::notifyFirstFrameShown() {
    if (firstFrameShown_ || !shared_ || !shared_->host) return;
    firstFrameShown_ = true;
    firstFrameMs_ = shared_->host->nowMs();
}

void UpdateService::checkNow() {
    if (checking_ || installing_) return;
    startCheck(true);
    emitState();
}

void UpdateService::downloadAndInstall() {
    if (!shared_ || !shared_->host || checking_ || installing_) return;
    if (state_.phase != UpdatePhase::Available ||
        state_.installUi != UpdateInstallUi::Available || !hasAsset()) {
        return;
    }
    installing_ = true;
    state_.phase = UpdatePhase::Downloading;
    state_.downloadReceived = 0;
    state_.downloadTotal = assetSize_;
    state_.error.clear();
    state_.installDebPath.clear();
    state_.installCommand.clear();
    emitState();

    auto shared = shared_;
    const std::string assetName = assetName_;
    const std::string assetUrl = assetUrl_;
    const std::string assetSha256 = assetSha256_;
    const long long assetSize = assetSize_;
    const UpdateSystemInfo info = systemInfo_;
    const std::string cacheDir = shared_->host->cacheDir();
    try {
        std::thread([shared, assetName, assetUrl, assetSha256, assetSize, info,
                     cacheDir]() {
            UpdateService::installWorker(shared, assetName, assetUrl,
                                         assetSha256, assetSize, info,
                                         cacheDir);
        }).detach();
    } catch (const std::system_error& error) {
        installing_ = false;
        state_.phase = UpdatePhase::InstallFailed;
        state_.error =
            std::string("cannot start update install: ") + error.what();
        emitState();
    }
}

void UpdateService::installWorker(std::shared_ptr<Shared> shared,
                                  std::string assetName,
                                  std::string assetUrl,
                                  std::string assetSha256, long long assetSize,
                                  UpdateSystemInfo info,
                                  std::string cacheDir) {
    std::error_code ec;
    std::filesystem::create_directories(cacheDir, ec);
    if (ec) {
        postInstallDone(shared, false,
                        "Cannot create update cache directory: " +
                            ec.message(),
                        "", "");
        return;
    }
    const std::string dest = cacheDir + "/" + assetName;
    const std::string part = dest + ".part";
    std::filesystem::remove(part, ec);
    postInstallProgress(shared, UpdatePhase::Downloading, 0, assetSize);
    auto downloaded = shared->host->http().download(
        assetUrl, part, assetSize, kDownloadTimeoutMs,
        [&](long long received, long long) {
            postInstallProgress(shared, UpdatePhase::Downloading, received,
                                assetSize);
            return true;
        });
    if (!downloaded) {
        std::filesystem::remove(part, ec);
        postInstallDone(shared, false,
                        "Download failed: " + downloaded.error().message, "",
                        "");
        return;
    }
    std::filesystem::rename(part, dest, ec);
    if (ec) {
        std::filesystem::remove(part, ec);
        postInstallDone(shared, false,
                        "Cannot store downloaded file: " + ec.message(), "",
                        "");
        return;
    }

    postInstallProgress(shared, UpdatePhase::Verifying, assetSize, assetSize);
    std::error_code sizeError;
    const std::uintmax_t fileSize = std::filesystem::file_size(dest, sizeError);
    if (sizeError || static_cast<long long>(fileSize) != assetSize) {
        std::filesystem::remove(dest, ec);
        postInstallDone(shared, false,
                        "Downloaded file size does not match the manifest", "",
                        "");
        return;
    }
    std::string digest;
    {
        std::ifstream in(dest, std::ios::binary);
        if (!in) {
            std::filesystem::remove(dest, ec);
            postInstallDone(shared, false,
                            "Cannot read downloaded file for verification", "",
                            "");
            return;
        }
        Sha256 sha;
        char buffer[65536];
        while (in) {
            in.read(buffer, sizeof(buffer));
            const std::streamsize got = in.gcount();
            if (got > 0) {
                sha.update(reinterpret_cast<const std::uint8_t*>(buffer),
                           static_cast<std::size_t>(got));
            }
        }
        if (in.bad()) {
            std::filesystem::remove(dest, ec);
            postInstallDone(shared, false,
                            "Cannot read downloaded file for verification", "",
                            "");
            return;
        }
        digest = sha.finishHex();
    }
    if (digest != assetSha256) {
        std::filesystem::remove(dest, ec);
        postInstallDone(shared, false,
                        "Downloaded file failed sha256 verification", "", "");
        return;
    }

    postInstallProgress(shared, UpdatePhase::Installing, assetSize, assetSize);
    InstallCommandResult install = shared->host->installDeb(dest);
    if (!install.started || install.exitCode != 0) {
        std::string error;
        if (!install.started) {
            error = "pkexec could not be started";
            if (!install.error.empty()) error += ": " + install.error;
        } else if (install.exitCode == 126) {
            error = "pkexec authorization was cancelled or unavailable";
        } else if (install.exitCode == 127) {
            error = "pkexec or apt-get was not found";
        } else {
            error = "apt-get exited with status " +
                    std::to_string(install.exitCode);
        }
        postInstallDone(shared, false, std::move(error), dest,
                        manualInstallCommand(dest));
        return;
    }

    std::filesystem::remove(dest, ec);
    if (!shared->host->spawnRestart(info.executablePath, info.configPath,
                                    info.configFromEnvironment)) {
        postInstallDone(
            shared, false,
            "Installed, but could not restart; run popterm --restart", "",
            "popterm --restart");
        return;
    }
    postInstallDone(shared, true, "", "", "");
}

bool UpdateService::openPage() {
    if (!shared_ || !shared_->host || state_.pageUrl.empty()) return false;
    const bool ok = shared_->host->openUrl(state_.pageUrl);
    if (!ok) logWarn("update: cannot open release page");
    return ok;
}

void UpdateService::startCheck(bool manual) {
    if (checking_ || installing_ || !shared_ || !shared_->host) return;
    checking_ = true;
    manualCheck_ = manual;
    state_.checking = true;

    auto shared = shared_;
    const std::string version = currentVersion_;
    const std::string url =
        manifestUrl_.empty() ? std::string(kDefaultUpdateManifestUrl)
                             : manifestUrl_;
    try {
        std::thread([shared, version, url]() {
            UpdateCheckOutcome outcome;
            auto result = checkForUpdates(version, url, shared->host->http());
            if (result) {
                outcome.ok = true;
                outcome.result = std::move(*result);
            } else {
                outcome.error = result.error().message;
            }
            std::function<void()> wake;
            {
                std::lock_guard lock(shared->mutex);
                if (shared->abandoned) return;
                shared->outcome = std::move(outcome);
                shared->resultReady = true;
                wake = shared->wake;
            }
            if (wake) wake();
        }).detach();
    } catch (const std::system_error& error) {
        checking_ = false;
        manualCheck_ = false;
        state_.checking = false;
        state_.phase = UpdatePhase::CheckFailed;
        state_.error =
            std::string("cannot start update check: ") + error.what();
    }
}

std::int64_t UpdateService::autoDueMs(std::int64_t now) const {
    (void)now;
    std::int64_t base = 0;
    if (lastFailureMs_ > 0) {
        const int shift =
            std::clamp(consecutiveFailures_ - 1, 0, kMaxFailureShift);
        const std::int64_t delay =
            std::min<std::int64_t>(kRetryBaseMs << shift, kDayMs);
        base = lastFailureMs_ + delay;
    } else if (lastSuccessMs_ > 0) {
        base = lastSuccessMs_ + kDayMs;
    }
    return std::max(base, firstFrameMs_ + kFirstCheckDelayMs);
}

std::optional<std::int64_t> UpdateService::nextTimeoutMs() const {
    if (!autoCheck_ || !firstFrameShown_ || checking_ || installing_ ||
        !shared_ || !shared_->host) {
        return std::nullopt;
    }
    const std::int64_t now = shared_->host->nowMs();
    const std::int64_t due = autoDueMs(now);
    return std::max<std::int64_t>(0, due - now);
}

void UpdateService::tick() {
    if (!shared_ || !shared_->host) return;
    bool changed = false;
    UpdateCheckOutcome outcome;
    bool hasOutcome = false;
    UpdatePhase progressPhase = UpdatePhase::Downloading;
    long long progressReceived = 0;
    long long progressTotal = 0;
    bool hasProgress = false;
    bool installDone = false;
    bool installSuccess = false;
    std::string installError;
    std::string installDebPath;
    std::string installCommand;
    {
        std::lock_guard lock(shared_->mutex);
        if (shared_->resultReady) {
            outcome = std::move(shared_->outcome);
            shared_->resultReady = false;
            hasOutcome = true;
        }
        if (shared_->installProgressDirty) {
            shared_->installProgressDirty = false;
            progressPhase = shared_->installPhase;
            progressReceived = shared_->downloadReceived;
            progressTotal = shared_->downloadTotal;
            hasProgress = true;
        }
        if (shared_->installDone) {
            shared_->installDone = false;
            installDone = true;
            installSuccess = shared_->installSuccess;
            installError = shared_->installError;
            installDebPath = shared_->installDebPath;
            installCommand = shared_->installCommand;
        }
    }
    const std::int64_t now = shared_->host->nowMs();

    if (hasProgress) {
        state_.phase = progressPhase;
        state_.downloadReceived = progressReceived;
        state_.downloadTotal = progressTotal;
        changed = true;
    }
    if (installDone) {
        installing_ = false;
        state_.downloadReceived = 0;
        state_.downloadTotal = 0;
        if (installSuccess) {
            state_.phase = UpdatePhase::UpToDate;
            state_.error.clear();
            state_.installDebPath.clear();
            state_.installCommand.clear();
            logInfo("update: installed and restarted");
        } else {
            state_.phase = UpdatePhase::InstallFailed;
            state_.error = installError;
            state_.installDebPath = installDebPath;
            state_.installCommand = installCommand;
            logWarn("update: install failed: {}", installError.c_str());
        }
        changed = true;
    }

    if (hasOutcome) {
        checking_ = false;
        state_.checking = false;
        const bool manual = manualCheck_;
        manualCheck_ = false;
        if (outcome.ok) {
            lastSuccessMs_ = now;
            lastFailureMs_ = 0;
            consecutiveFailures_ = 0;
            state_.hasLastChecked = true;
            state_.lastCheckedMs = now;
            state_.latestVersion = outcome.result.latestVersion;
            state_.pageUrl = outcome.result.pageUrl;
            state_.notes = outcome.result.notes;
            state_.error.clear();
            state_.phase = outcome.result.updateAvailable
                               ? UpdatePhase::Available
                               : UpdatePhase::UpToDate;
            assetName_.clear();
            assetUrl_.clear();
            assetSha256_.clear();
            assetSize_ = 0;
            if (systemInfo_.linuxHost && systemEligible_ &&
                outcome.result.updateAvailable) {
                const UpdateAsset* asset = findUpdateAsset(
                    outcome.result.manifest, "linux", "amd64", "ubuntu",
                    systemInfo_.distroVersion);
                if (asset) {
                    assetName_ = asset->name;
                    assetUrl_ = asset->url;
                    assetSha256_ = asset->sha256;
                    assetSize_ = asset->size;
                }
            }
            recomputeInstallUi();
            UpdateState persisted;
            persisted.lastSuccessMs = lastSuccessMs_;
            persisted.latestVersion = state_.latestVersion;
            persisted.pageUrl = state_.pageUrl;
            persisted.notes = state_.notes;
            persisted.assetName = assetName_;
            persisted.assetUrl = assetUrl_;
            persisted.assetSha256 = assetSha256_;
            persisted.assetSize = assetSize_;
            if (auto saved =
                    saveUpdateState(shared_->host->statePath(), persisted);
                !saved) {
                logWarn("update: cannot save state: {}",
                        saved.error().message.c_str());
            }
            logInfo("update: current {} latest {} ({})", currentVersion_,
                    state_.latestVersion,
                    outcome.result.updateAvailable ? "update available"
                                                   : "up to date");
        } else {
            if (consecutiveFailures_ < 16) ++consecutiveFailures_;
            lastFailureMs_ = now;
            if (manual) {
                state_.phase = UpdatePhase::CheckFailed;
                state_.error = outcome.error;
            } else {
                logWarn("update: automatic check failed: {}",
                        outcome.error.c_str());
            }
        }
        changed = true;
    }

    if (!checking_ && !installing_ && autoCheck_ && firstFrameShown_ &&
        now >= autoDueMs(now)) {
        startCheck(false);
        changed = true;
    }
    if (changed) emitState();
}

void UpdateService::emitState() {
    if (onState_) onState_(state_);
}

UpdateUiState UpdateService::state() const { return state_; }

bool UpdateService::hasKnownUpdate() const {
    return !state_.latestVersion.empty() &&
           isNewerVersion(state_.latestVersion, currentVersion_);
}

std::string UpdateService::knownLatestVersion() const {
    return hasKnownUpdate() ? state_.latestVersion : std::string();
}

bool UpdateService::hasAsset() const {
    return !assetName_.empty() && !assetUrl_.empty() &&
           !assetSha256_.empty() && assetSize_ > 0;
}

void UpdateService::recomputeInstallUi() {
    if (!systemInfo_.linuxHost) {
        state_.installUi = UpdateInstallUi::Hidden;
        state_.installBlockedReasonEn.clear();
        state_.installBlockedReasonZh.clear();
        return;
    }
    if (!systemEligible_) {
        state_.installUi = UpdateInstallUi::Blocked;
        state_.installBlockedReasonEn = systemBlockReasonEn_;
        state_.installBlockedReasonZh = systemBlockReasonZh_;
        return;
    }
    if (!hasAsset()) {
        state_.installUi = UpdateInstallUi::Blocked;
        state_.installBlockedReasonEn = kNoPackageEn;
        state_.installBlockedReasonZh = kNoPackageZh;
        return;
    }
    state_.installUi = UpdateInstallUi::Available;
    state_.installBlockedReasonEn.clear();
    state_.installBlockedReasonZh.clear();
}

}  // namespace pt
