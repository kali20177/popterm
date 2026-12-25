// Background update checks, downloads/install scheduling, persisted state and
// UI state.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "app/UpdateHost.h"
#include "app/UpdateManifest.h"
#include "core/UpdateUi.h"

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

    // Main-thread setter for the wake callback; the worker calls it after
    // posting progress or a result.
    void setWake(std::function<void()> wake);

    // Applies [update] check/url changes immediately to future checks.
    void setConfig(bool autoCheck, std::string manifestUrl);

    // Starts the 30-second first-check delay once the resident is ready to
    // present: after the first rendered frame, or the first idle turn of a
    // hidden cold start.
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
    // True once the background system probe has finished.
    bool systemInfoReady() const;

private:
    void startCheck(bool manual);
    void emitState();
    void applySystemInfo(const UpdateSystemInfo& info);
    void selectLinuxAsset();
    void persistKnownState();
    std::int64_t autoDueMs() const;
    void recomputeInstallUi();
    bool hasAsset() const;

    static void installWorker(std::shared_ptr<Shared> shared,
                              UpdateAsset asset, UpdateSystemInfo info,
                              std::string cacheDir);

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
    UpdateBilingualText systemBlockReason_{};
    UpdateAsset asset_;
    UpdateManifest lastManifest_;
};

}  // namespace pt
