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
#include "core/HttpUrl.h"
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

    bool systemInfoReady = false;
    bool systemInfoDirty = false;
    UpdateSystemInfo systemInfo;

    UpdatePhase installPhase = UpdatePhase::Downloading;
    long long downloadReceived = 0;
    long long downloadTotal = 0;
    bool installProgressDirty = false;
    bool installDone = false;
    bool installSuccess = false;
    UpdateLocalizedText installError;
    std::string installDebPath;
    std::string installCommand;

    // Runs `mutate` under the shared lock unless the service is gone, then
    // wakes the main loop outside the lock.
    template <typename Fn>
    void post(Fn&& mutate) {
        std::function<void()> callback;
        {
            std::lock_guard lock(mutex);
            if (abandoned) return;
            mutate(*this);
            callback = wake;
        }
        if (callback) callback();
    }
};

namespace {

constexpr std::int64_t kDayMs = 24 * 60 * 60 * 1000LL;
constexpr std::int64_t kFirstCheckDelayMs = 30 * 1000LL;
constexpr std::int64_t kRetryBaseMs = 30 * 60 * 1000LL;
constexpr int kMaxFailureShift = 6;  // 30 min << 6 = 32 h -> capped at 24 h
constexpr int kDownloadTimeoutMs = 120000;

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

UpdateLocalizedText localizedError(UpdateBilingualText text,
                                   std::string_view detail = {}) {
    UpdateLocalizedText out{text.en, text.zh};
    out.en += detail;
    out.zh += detail;
    return out;
}

void postInstallProgress(const std::shared_ptr<UpdateService::Shared>& shared,
                         UpdatePhase phase, long long received,
                         long long total) {
    shared->post([&](UpdateService::Shared& state) {
        state.installPhase = phase;
        state.downloadReceived = received;
        state.downloadTotal = total;
        state.installProgressDirty = true;
    });
}

void postInstallDone(const std::shared_ptr<UpdateService::Shared>& shared,
                     bool success, UpdateLocalizedText error,
                     std::string debPath, std::string command) {
    shared->post([&](UpdateService::Shared& state) {
        state.installDone = true;
        state.installSuccess = success;
        state.installError = std::move(error);
        state.installDebPath = std::move(debPath);
        state.installCommand = std::move(command);
    });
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
    state_.installUi = UpdateInstallUi::Hidden;

    if (!shared_->host) return;
    auto loaded = loadUpdateState(shared_->host->statePath());
    if (!loaded) {
        logWarn("update: ignoring update state: {}",
                loaded.error().message.c_str());
    } else {
        lastSuccessMs_ = loaded->lastSuccessMs;
        state_.latestVersion = loaded->latestVersion;
        state_.pageUrl = loaded->pageUrl;
        state_.notes = loaded->notes;
        asset_ = loaded->asset;
        state_.hasLastChecked = lastSuccessMs_ > 0;
        state_.lastCheckedMs = lastSuccessMs_;
        if (hasKnownUpdate()) {
            state_.phase = UpdatePhase::Available;
        } else if (state_.hasLastChecked) {
            state_.phase = UpdatePhase::UpToDate;
        } else {
            state_.phase = UpdatePhase::Idle;
        }
    }
    recomputeInstallUi();

    // Probing dpkg/os-release can touch several files and directories; keep
    // it off the main thread so it never enters the cold-start path.
    auto shared = shared_;
    try {
        std::thread([shared]() {
            UpdateSystemInfo info;
            if (shared->host) info = shared->host->systemInfo();
            shared->post([&](UpdateService::Shared& state) {
                state.systemInfo = info;
                state.systemInfoReady = true;
                state.systemInfoDirty = true;
            });
        }).detach();
    } catch (const std::system_error& error) {
        logWarn("update: cannot start system probe: {}", error.what());
    }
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
    if (installing_) return;
    if (checking_) {
        // Share the in-flight check, but make its failure visible: the user
        // explicitly asked for this result.
        if (!manualCheck_) {
            manualCheck_ = true;
            emitState();
        }
        return;
    }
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
    state_.downloadTotal = asset_.size;
    state_.error = {};
    state_.installDebPath.clear();
    state_.installCommand.clear();
    emitState();

    auto shared = shared_;
    const UpdateAsset asset = asset_;
    const UpdateSystemInfo info = systemInfo_;
    const std::string cacheDir = shared_->host->cacheDir();
    try {
        std::thread([shared, asset, info, cacheDir]() {
            UpdateService::installWorker(shared, asset, info, cacheDir);
        }).detach();
    } catch (const std::system_error& error) {
        installing_ = false;
        state_.phase = UpdatePhase::InstallFailed;
        state_.error = localizedError(kUpdateErrorStartInstall, error.what());
        emitState();
    }
}

void UpdateService::installWorker(std::shared_ptr<Shared> shared,
                                  UpdateAsset asset, UpdateSystemInfo info,
                                  std::string cacheDir) {
    std::error_code ec;
    std::filesystem::create_directories(cacheDir, ec);
    if (ec) {
        postInstallDone(shared, false,
                        localizedError(kUpdateErrorCacheDir, ec.message()), "",
                        "");
        return;
    }
    const std::string dest = cacheDir + "/" + asset.name;
    const std::string part = dest + ".part";
    std::filesystem::remove(part, ec);
    postInstallProgress(shared, UpdatePhase::Downloading, 0, asset.size);
    auto downloaded = shared->host->http().download(
        asset.url, part, asset.size, kDownloadTimeoutMs,
        [&](long long received, long long) {
            postInstallProgress(shared, UpdatePhase::Downloading, received,
                                asset.size);
            return true;
        });
    if (!downloaded) {
        std::filesystem::remove(part, ec);
        postInstallDone(
            shared, false,
            localizedError(kUpdateErrorDownloadFailed,
                           downloaded.error().message),
            "", "");
        return;
    }
    std::filesystem::rename(part, dest, ec);
    if (ec) {
        std::filesystem::remove(part, ec);
        postInstallDone(shared, false,
                        localizedError(kUpdateErrorStoreFile, ec.message()),
                        "", "");
        return;
    }

    postInstallProgress(shared, UpdatePhase::Verifying, asset.size, asset.size);
    std::error_code sizeError;
    const std::uintmax_t fileSize = std::filesystem::file_size(dest, sizeError);
    if (sizeError || static_cast<long long>(fileSize) != asset.size) {
        std::filesystem::remove(dest, ec);
        postInstallDone(shared, false,
                        localizedError(kUpdateErrorSizeMismatch), "", "");
        return;
    }
    std::string digest;
    {
        std::ifstream in(dest, std::ios::binary);
        if (!in) {
            std::filesystem::remove(dest, ec);
            postInstallDone(shared, false,
                            localizedError(kUpdateErrorReadDownloaded), "", "");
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
                            localizedError(kUpdateErrorReadDownloaded), "",
                            "");
            return;
        }
        digest = sha.finishHex();
    }
    if (digest != asset.sha256) {
        std::filesystem::remove(dest, ec);
        postInstallDone(shared, false, localizedError(kUpdateErrorSha256), "",
                        "");
        return;
    }

    postInstallProgress(shared, UpdatePhase::Installing, asset.size, asset.size);
    auto install = shared->host->installDeb(dest);
    if (!install || *install != 0) {
        UpdateLocalizedText error;
        if (!install) {
            error = localizedError(kUpdateErrorPkexecStart);
            if (!install.error().message.empty()) {
                error.en += ": " + install.error().message;
                error.zh += "：" + install.error().message;
            }
        } else if (*install == 126) {
            error = localizedError(kUpdateErrorPkexecCancelled);
        } else if (*install == 127) {
            error = localizedError(kUpdateErrorPkexecNotFound);
        } else {
            error = localizedError(kUpdateErrorAptExited,
                                   std::to_string(*install));
        }
        postInstallDone(shared, false, std::move(error), dest,
                        manualInstallCommand(dest));
        return;
    }

    std::filesystem::remove(dest, ec);
    auto restarted = shared->host->spawnRestart(
        info.executablePath, info.configPath, info.configFromEnvironment);
    if (!restarted) {
        postInstallDone(shared, false, localizedError(kUpdateErrorRestart), "",
                        "popterm --restart");
        return;
    }
    postInstallDone(shared, true, UpdateLocalizedText{}, "", "");
}

bool UpdateService::openPage() {
    if (!shared_ || !shared_->host || state_.pageUrl.empty()) return false;
    auto opened = shared_->host->openUrl(state_.pageUrl);
    if (!opened) {
        logWarn("update: cannot open release page: {}",
                opened.error().message.c_str());
        state_.pageOpenFailed = true;
        emitState();
        return false;
    }
    if (state_.pageOpenFailed) {
        state_.pageOpenFailed = false;
        emitState();
    }
    return true;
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
            shared->post([&](UpdateService::Shared& state) {
                state.outcome = std::move(outcome);
                state.resultReady = true;
            });
        }).detach();
    } catch (const std::system_error& error) {
        checking_ = false;
        manualCheck_ = false;
        state_.checking = false;
        state_.phase = UpdatePhase::CheckFailed;
        state_.error = localizedError(kUpdateErrorStartCheck, error.what());
    }
}

std::int64_t UpdateService::autoDueMs() const {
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
    const std::int64_t due = autoDueMs();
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
    UpdateLocalizedText installError;
    std::string installDebPath;
    std::string installCommand;
    bool hasSystemInfo = false;
    UpdateSystemInfo probedInfo;
    {
        std::lock_guard lock(shared_->mutex);
        if (shared_->systemInfoDirty) {
            shared_->systemInfoDirty = false;
            probedInfo = shared_->systemInfo;
            hasSystemInfo = true;
        }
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

    if (hasSystemInfo) {
        applySystemInfo(probedInfo);
        changed = true;
    }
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
            state_.error = {};
            state_.installDebPath.clear();
            state_.installCommand.clear();
            logInfo("update: installed and restarted");
        } else {
            state_.phase = UpdatePhase::InstallFailed;
            state_.error = std::move(installError);
            state_.installDebPath = installDebPath;
            state_.installCommand = installCommand;
            logWarn("update: install failed: {}", state_.error.en.c_str());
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
            state_.latestVersion = outcome.result.manifest.version;
            state_.pageUrl = outcome.result.manifest.page;
            state_.notes = outcome.result.manifest.notes;
            state_.error = {};
            state_.pageOpenFailed = false;
            state_.phase = outcome.result.updateAvailable
                               ? UpdatePhase::Available
                               : UpdatePhase::UpToDate;
            lastManifest_ = std::move(outcome.result.manifest);
            asset_ = {};
            selectLinuxAsset();
            persistKnownState();
            logInfo("update: current {} latest {} ({})", currentVersion_,
                    state_.latestVersion,
                    outcome.result.updateAvailable ? "update available"
                                                   : "up to date");
        } else {
            if (consecutiveFailures_ < 16) ++consecutiveFailures_;
            lastFailureMs_ = now;
            if (manual) {
                // Keep a known successful result usable after a failed manual
                // check: the error is shown alongside it instead of hiding
                // the update details and download button.
                const bool keepKnownResult =
                    lastSuccessMs_ > 0 &&
                    state_.phase == UpdatePhase::Available;
                if (!keepKnownResult) {
                    state_.phase = UpdatePhase::CheckFailed;
                }
                state_.error = {outcome.error, outcome.error};
            } else {
                logWarn("update: automatic check failed: {}",
                        outcome.error.c_str());
            }
        }
        changed = true;
    }

    if (!checking_ && !installing_ && autoCheck_ && firstFrameShown_ &&
        now >= autoDueMs()) {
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

bool UpdateService::systemInfoReady() const {
    if (!shared_ || !shared_->host) return true;
    std::lock_guard lock(shared_->mutex);
    return shared_->systemInfoReady;
}

void UpdateService::applySystemInfo(const UpdateSystemInfo& info) {
    systemInfo_ = info;
    systemEligible_ = false;
    systemBlockReason_ = {};
    const bool supportedUbuntu = info.distroId == "ubuntu" &&
                                 (info.distroVersion == "22.04" ||
                                  info.distroVersion == "24.04" ||
                                  info.distroVersion == "26.04");
    if (!info.linuxHost) {
        state_.installUi = UpdateInstallUi::Hidden;
    } else if (!info.dpkgInstalled) {
        systemBlockReason_ = kUpdateReasonNeedDeb;
    } else if (!supportedUbuntu) {
        systemBlockReason_ = kUpdateReasonUbuntuOnly;
    } else if (info.arch != "amd64") {
        systemBlockReason_ = kUpdateReasonAmd64Only;
    } else {
        systemEligible_ = true;
    }
    if (!lastManifest_.assets.empty()) {
        selectLinuxAsset();
        // The background probe can finish after a check result; persist the
        // newly selected package so a restart before the next check still
        // knows which asset to download.
        persistKnownState();
    } else {
        recomputeInstallUi();
    }
}

void UpdateService::selectLinuxAsset() {
    if (!lastManifest_.assets.empty() &&
        state_.phase == UpdatePhase::Available) {
        asset_ = {};
        if (systemInfo_.linuxHost && systemEligible_) {
            const UpdateTarget target{"linux", "amd64", "ubuntu",
                                      systemInfo_.distroVersion};
            const UpdateAsset* asset = findUpdateAsset(lastManifest_, target);
            if (asset) asset_ = *asset;
        }
    }
    recomputeInstallUi();
}

void UpdateService::persistKnownState() {
    if (!shared_ || !shared_->host || lastSuccessMs_ <= 0) return;
    UpdateState persisted;
    persisted.lastSuccessMs = lastSuccessMs_;
    persisted.latestVersion = state_.latestVersion;
    persisted.pageUrl = state_.pageUrl;
    persisted.notes = state_.notes;
    persisted.asset = asset_;
    if (auto saved = saveUpdateState(shared_->host->statePath(), persisted);
        !saved) {
        logWarn("update: cannot save state: {}",
                saved.error().message.c_str());
    }
}

bool UpdateService::hasAsset() const {
    return isValidAssetName(asset_.name) && isHttpsUrl(asset_.url) &&
           isValidSha256Hex(asset_.sha256) && asset_.size > 0;
}

void UpdateService::recomputeInstallUi() {
    if (!systemInfo_.linuxHost) {
        state_.installUi = UpdateInstallUi::Hidden;
        state_.installBlockedReason = {};
        return;
    }
    if (!systemEligible_) {
        state_.installUi = UpdateInstallUi::Blocked;
        state_.installBlockedReason = systemBlockReason_;
        return;
    }
    if (!hasAsset()) {
        state_.installUi = UpdateInstallUi::Blocked;
        state_.installBlockedReason = kUpdateReasonNoPackage;
        return;
    }
    state_.installUi = UpdateInstallUi::Available;
    state_.installBlockedReason = {};
}

}  // namespace pt
