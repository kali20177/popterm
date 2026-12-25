// Background update checks, downloads/install scheduling, persisted state and
// UI state.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "app/UpdateHost.h"
#include "app/UpdateUi.h"

namespace pt {

class UpdateService {
public:
    struct Shared;
    using StateCallback = std::function<void(const UpdateUiState&)>;

    UpdateService(std::unique_ptr<UpdateHost> host, std::string currentVersion,
                  StateCallback onState);
    ~UpdateService();

    UpdateService(const UpdateService&) = delete;
    UpdateService& operator=(const UpdateService&) = delete;

    // Thread-safe: called from the worker when a check or install step
    // completes or progresses.
    void setWake(std::function<void()> wake);

    // Applies [update] check/url changes immediately to future checks.
    void setConfig(bool autoCheck, std::string manifestUrl);

    // Starts the 30-second first-check delay once the first frame is painted.
    void notifyFirstFrameShown();

    // Main-thread pump: drains a finished check/install, applies results and
    // starts an automatic check when one is due.
    void tick();

    // Milliseconds until the next automatic check, or nullopt when automatic
    // checks are disabled, the first frame has not been shown, a check or
    // install is already in flight.
    std::optional<std::int64_t> nextTimeoutMs() const;

    // Manual check; ignored while another check or install is in flight.
    void checkNow();

    // Starts the Linux download/verify/pkexec-install/restart flow. Ignored
    // unless a newer version and an eligible package are available.
    void downloadAndInstall();

    // Opens the release page of the latest successful check, if any.
    bool openPage();

    UpdateUiState state() const;
    bool hasKnownUpdate() const;
    std::string knownLatestVersion() const;

private:
    void startCheck(bool manual);
    void emitState();
    std::int64_t autoDueMs(std::int64_t now) const;
    void recomputeInstallUi();
    bool hasAsset() const;

    static void installWorker(std::shared_ptr<Shared> shared,
                              std::string assetName, std::string assetUrl,
                              std::string assetSha256, long long assetSize,
                              UpdateSystemInfo info, std::string cacheDir);

    std::shared_ptr<Shared> shared_;
    std::string currentVersion_;
    StateCallback onState_;

    bool autoCheck_ = true;
    std::string manifestUrl_;

    bool firstFrameShown_ = false;
    std::int64_t firstFrameMs_ = 0;

    std::int64_t lastSuccessMs_ = 0;
    std::int64_t lastFailureMs_ = 0;
    int consecutiveFailures_ = 0;

    bool checking_ = false;
    bool manualCheck_ = false;
    bool installing_ = false;
    UpdateUiState state_;

    UpdateSystemInfo systemInfo_;
    bool systemEligible_ = false;
    std::string systemBlockReasonEn_;
    std::string systemBlockReasonZh_;
    std::string assetName_;
    std::string assetUrl_;
    std::string assetSha256_;
    long long assetSize_ = 0;
};

}  // namespace pt
