// UpdateService scheduling, persistence, backoff and state transitions,
// driven through a fake host environment (no network, no real clock).
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "app/UpdateHost.h"
#include "app/UpdateService.h"
#include "app/UpdateState.h"
#include "core/Sha256.h"
#include "core/UpdateUi.h"
#include "platform/HttpClient.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, \
                         __LINE__, #cond);                              \
            ++gFailures;                                                \
        }                                                               \
    } while (0)

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

constexpr const char* kManifestUrl =
    "https://example.invalid/releases/latest/download/update.json";

std::string manifestWithAsset(const std::string& version,
                              const std::string& name, const std::string& url,
                              const std::string& content,
                              const std::string& notes = "") {
    return R"({"schema":1,"version":")" + version +
           R"(","tag":"v)" + version +
           R"(","page":"https://example.invalid/releases/tag/v)" + version +
           R"(","published_at":"2026-12-25T00:00:00Z","notes":")" + notes +
           R"(","assets":[{"platform":"linux","arch":"amd64","distro":"ubuntu","release":"26.04","name":")" +
           name + R"(","url":")" + url + R"(","sha256":")" +
           sha256Hex(content) + R"(","size":)" + std::to_string(content.size()) +
           R"(}]})";
}

std::string manifestFor(const std::string& version,
                        const std::string& notes = "") {
    return manifestWithAsset(version, "popterm_" + version +
                                          "_amd64_ubuntu26.04.deb",
                             "https://example.invalid/a.deb", "0123456789",
                             notes);
}

UpdateSystemInfo eligibleInfo() {
    UpdateSystemInfo info;
    info.linuxHost = true;
    info.dpkgInstalled = true;
    info.distroId = "ubuntu";
    info.distroVersion = "26.04";
    info.arch = "amd64";
    info.executablePath = "/usr/bin/popterm";
    info.configPath = "/home/user/.config/popterm/config.toml";
    info.configFromEnvironment = false;
    return info;
}

class FakeHttp final : public HttpClient {
public:
    void setResult(Result<std::string> result) {
        std::lock_guard lock(mutex_);
        result_ = std::move(result);
    }

    void setBlock(bool block) {
        std::lock_guard lock(mutex_);
        block_ = block;
        entered_ = false;
        released_ = false;
    }

    bool waitEntered() {
        std::unique_lock lock(mutex_);
        return cv_.wait_for(lock, std::chrono::seconds(2),
                            [&] { return entered_; });
    }

    void release() {
        std::lock_guard lock(mutex_);
        released_ = true;
        cv_.notify_all();
    }

    int calls() const {
        std::lock_guard lock(mutex_);
        return calls_;
    }

    void setDownload(std::string content, bool fail = false,
                     std::string error = {}) {
        std::lock_guard lock(mutex_);
        downloadContent_ = std::move(content);
        downloadFail_ = fail;
        downloadError_ = std::move(error);
        progressEntered_ = false;
        progressReleased_ = false;
    }

    void setBlockDownloadProgress(bool block) {
        std::lock_guard lock(mutex_);
        blockProgress_ = block;
    }

    bool waitProgressEntered() {
        std::unique_lock lock(mutex_);
        return cv_.wait_for(lock, std::chrono::seconds(2),
                            [&] { return progressEntered_; });
    }

    void releaseProgress() {
        std::lock_guard lock(mutex_);
        progressReleased_ = true;
        cv_.notify_all();
    }

    int downloadCalls() const {
        std::lock_guard lock(mutex_);
        return downloadCalls_;
    }

    std::string lastDownloadUrl() const {
        std::lock_guard lock(mutex_);
        return lastDownloadUrl_;
    }

    Result<std::string> get(std::string_view url, std::size_t maxBytes,
                            int timeoutMs) override {
        (void)url;
        (void)maxBytes;
        (void)timeoutMs;
        std::unique_lock lock(mutex_);
        ++calls_;
        entered_ = true;
        cv_.notify_all();
        if (block_) cv_.wait(lock, [&] { return released_; });
        return result_;
    }

    Result<void> download(
        std::string_view url, const std::string& destPath, long long maxBytes,
        int timeoutMs,
        std::function<bool(long long, long long)> onProgress) override {
        (void)timeoutMs;
        std::string content;
        bool failed = false;
        std::string error;
        {
            std::lock_guard lock(mutex_);
            ++downloadCalls_;
            lastDownloadUrl_ = std::string(url);
            content = downloadContent_;
            failed = downloadFail_;
            error = downloadError_;
        }
        std::error_code ec;
        if (failed) {
            std::filesystem::remove(destPath, ec);
            return fail(error);
        }
        if (static_cast<long long>(content.size()) > maxBytes) {
            std::filesystem::remove(destPath, ec);
            return fail("response exceeds size limit");
        }
        std::ofstream out(destPath, std::ios::binary | std::ios::trunc);
        if (!out) return fail("cannot write download file");
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.close();
        if (!out) {
            std::filesystem::remove(destPath, ec);
            return fail("write failed");
        }
        if (onProgress) {
            if (!onProgress(static_cast<long long>(content.size()) / 2,
                            static_cast<long long>(content.size()))) {
                std::filesystem::remove(destPath, ec);
                return fail("download cancelled");
            }
            if (blockProgress_) {
                std::unique_lock lock(mutex_);
                progressEntered_ = true;
                cv_.notify_all();
                cv_.wait(lock, [&] { return progressReleased_; });
            }
            if (!onProgress(static_cast<long long>(content.size()),
                            static_cast<long long>(content.size()))) {
                std::filesystem::remove(destPath, ec);
                return fail("download cancelled");
            }
        }
        return {};
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    Result<std::string> result_ = std::string("{}");
    bool block_ = false;
    bool entered_ = false;
    bool released_ = false;
    int calls_ = 0;
    std::string downloadContent_;
    bool downloadFail_ = false;
    std::string downloadError_;
    int downloadCalls_ = 0;
    std::string lastDownloadUrl_;
    bool blockProgress_ = false;
    bool progressEntered_ = false;
    bool progressReleased_ = false;
};

struct RestartCall {
    std::string executablePath;
    std::string configPath;
    bool passConfig = false;
};

struct FakeSystem {
    FakeHttp http;
    std::int64_t now = 1'000'000;
    std::string statePath;
    std::string cacheDir;
    Result<void> openResult = {};
    std::vector<std::string> opened;
    UpdateSystemInfo info;
    Result<int> installResult = 0;
    Result<void> restartResult = {};
    std::vector<std::string> installCalls;
    std::vector<RestartCall> restarts;
    std::mutex probeMutex;
    std::condition_variable probeCv;
    bool blockProbe = false;
    bool probeEntered = false;
    bool probeReleased = false;
    bool waitProbeEntered() {
        std::unique_lock lock(probeMutex);
        return probeCv.wait_for(lock, std::chrono::seconds(2),
                                [&] { return probeEntered; });
    }
    void releaseProbe() {
        std::lock_guard lock(probeMutex);
        probeReleased = true;
        probeCv.notify_all();
    }
    std::mutex installMutex;
    std::condition_variable installCv;
    bool blockInstall = false;
    bool installEntered = false;
    bool installReleased = false;

    bool waitInstallEntered() {
        std::unique_lock lock(installMutex);
        return installCv.wait_for(lock, std::chrono::seconds(2),
                                  [&] { return installEntered; });
    }

    void releaseInstall() {
        std::lock_guard lock(installMutex);
        installReleased = true;
        installCv.notify_all();
    }
};

class FakeHost final : public UpdateHost {
public:
    explicit FakeHost(std::shared_ptr<FakeSystem> system)
        : system_(std::move(system)) {}

    HttpClient& http() override { return system_->http; }
    std::int64_t nowMs() const override { return system_->now; }
    std::string statePath() const override { return system_->statePath; }
    std::string cacheDir() const override { return system_->cacheDir; }
    Result<void> openUrl(std::string_view url) override {
        system_->opened.emplace_back(url);
        return system_->openResult;
    }
    UpdateSystemInfo systemInfo() const override {
        std::unique_lock lock(system_->probeMutex);
        system_->probeEntered = true;
        system_->probeCv.notify_all();
        if (system_->blockProbe) {
            system_->probeCv.wait(lock, [&] { return system_->probeReleased; });
        }
        return system_->info;
    }
    Result<int> installDeb(const std::string& debPath) override {
        std::unique_lock lock(system_->installMutex);
        system_->installCalls.push_back(debPath);
        system_->installEntered = true;
        system_->installCv.notify_all();
        if (system_->blockInstall) {
            system_->installCv.wait(
                lock, [&] { return system_->installReleased; });
        }
        return system_->installResult;
    }
    Result<void> spawnRestart(const std::string& executablePath,
                              const std::string& configPath,
                              bool passConfig) override {
        system_->restarts.push_back(
            RestartCall{executablePath, configPath, passConfig});
        return system_->restartResult;
    }

private:
    std::shared_ptr<FakeSystem> system_;
};

std::string makeTempDir() {
    static int counter = 0;
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() /
        ("popterm-update-service-" + std::to_string(::getpid()) + "-" +
         std::to_string(++counter));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir.string();
}

struct Harness {
    std::shared_ptr<FakeSystem> sysPtr = std::make_shared<FakeSystem>();
    FakeSystem& sys = *sysPtr;
    std::string dir;
    std::vector<UpdateUiState> states;
    std::unique_ptr<UpdateService> service;

    explicit Harness(const std::string& currentVersion = "0.0.2",
                     UpdateSystemInfo info = {}) {
        sys.info = std::move(info);
        dir = makeTempDir();
        sys.statePath = dir + "/update-state";
        sys.cacheDir = dir + "/cache";
        service = std::make_unique<UpdateService>(
            std::make_unique<FakeHost>(sysPtr), currentVersion,
            [this](const UpdateUiState& state) { states.push_back(state); });
        service->setConfig(true, kManifestUrl);
    }

    ~Harness() {
        service.reset();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    bool waitIdle(int timeoutMs = 2000) {
        for (int i = 0; i < timeoutMs; ++i) {
            service->tick();
            if (!service->state().checking && service->systemInfoReady()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }

    void showFirstFrame() { service->notifyFirstFrameShown(); }

    bool waitInstallDone(int timeoutMs = 2000) {
        for (int i = 0; i < timeoutMs; ++i) {
            service->tick();
            const UpdatePhase phase = service->state().phase;
            if (phase != UpdatePhase::Downloading &&
                phase != UpdatePhase::Verifying &&
                phase != UpdatePhase::Installing) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
};

void testStateRoundTrip() {
    const std::string dir = makeTempDir();
    const std::string path = dir + "/state";
    auto missing = loadUpdateState(path);
    CHECK(missing.has_value());
    if (missing) CHECK(missing->lastSuccessMs == 0);

    UpdateState state;
    state.lastSuccessMs = 1766620800123LL;
    state.latestVersion = "0.0.10";
    state.pageUrl = "https://example.invalid/releases/tag/v0.0.10";
    state.notes = "line one\nline two 中文";
    state.asset.name = "popterm_0.0.10_amd64_ubuntu26.04.deb";
    state.asset.url = "https://example.invalid/popterm.deb";
    state.asset.sha256 =
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    state.asset.size = 1234;
    CHECK(saveUpdateState(path, state).has_value());
    auto loaded = loadUpdateState(path);
    CHECK(loaded.has_value());
    if (loaded) {
        CHECK(loaded->lastSuccessMs == state.lastSuccessMs);
        CHECK(loaded->latestVersion == state.latestVersion);
        CHECK(loaded->pageUrl == state.pageUrl);
        CHECK(loaded->notes == state.notes);
        CHECK(loaded->asset.name == state.asset.name);
        CHECK(loaded->asset.url == state.asset.url);
        CHECK(loaded->asset.sha256 == state.asset.sha256);
        CHECK(loaded->asset.size == state.asset.size);
    }
    CHECK(!std::filesystem::exists(path + ".tmp"));

    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << "garbage\n";
    }
    CHECK(!loadUpdateState(path).has_value());

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void testFirstFrameDelayAndAutoCheck() {
    Harness h;
    CHECK(h.service->state().phase == UpdatePhase::Idle);
    CHECK(!h.service->state().hasLastChecked);
    CHECK(!h.service->nextTimeoutMs().has_value());

    h.showFirstFrame();
    auto timeout = h.service->nextTimeoutMs();
    CHECK(timeout.has_value());
    if (timeout) CHECK(*timeout == 30000);

    h.sys.now += 29999;
    h.service->tick();
    CHECK(h.sys.http.calls() == 0);
    CHECK(!h.service->state().checking);

    h.sys.http.setResult(manifestFor("0.0.3", "notes"));
    h.sys.now += 1;
    h.service->tick();
    CHECK(h.service->state().checking);
    CHECK(h.waitIdle());
    CHECK(h.sys.http.calls() == 1);
    const UpdateUiState state = h.service->state();
    CHECK(state.phase == UpdatePhase::Available);
    CHECK(state.latestVersion == "0.0.3");
    CHECK(state.notes == "notes");
    CHECK(state.pageUrl ==
          "https://example.invalid/releases/tag/v0.0.3");
    CHECK(state.hasLastChecked);
    CHECK(state.lastCheckedMs == h.sys.now);
    CHECK(!state.checking);
    CHECK(h.service->hasKnownUpdate());
    CHECK(h.service->knownLatestVersion() == "0.0.3");
    CHECK(!h.states.empty());
    CHECK(h.states.back().phase == UpdatePhase::Available);

    auto persisted = loadUpdateState(h.sys.statePath);
    CHECK(persisted.has_value());
    if (persisted) {
        CHECK(persisted->lastSuccessMs == h.sys.now);
        CHECK(persisted->latestVersion == "0.0.3");
        CHECK(persisted->pageUrl == state.pageUrl);
        CHECK(persisted->notes == "notes");
    }
    timeout = h.service->nextTimeoutMs();
    CHECK(timeout.has_value());
    if (timeout) CHECK(*timeout == 24LL * 60 * 60 * 1000);

    CHECK(h.service->openPage());
    CHECK(!h.service->state().pageOpenFailed);
    CHECK(h.sys.opened.size() == 1);
    if (!h.sys.opened.empty()) {
        CHECK(h.sys.opened.back() == state.pageUrl);
    }
    h.sys.openResult = fail("no browser");
    CHECK(!h.service->openPage());
    CHECK(h.service->state().pageOpenFailed);
    CHECK(!h.states.empty() && h.states.back().pageOpenFailed);
    h.sys.openResult = {};
    CHECK(h.service->openPage());
    CHECK(!h.service->state().pageOpenFailed);
}

void testManualUpToDateFailureAndRecovery() {
    Harness h;
    h.showFirstFrame();
    h.sys.http.setResult(manifestFor("0.0.2"));
    h.service->checkNow();
    CHECK(h.waitIdle());
    CHECK(h.service->state().phase == UpdatePhase::UpToDate);
    CHECK(!h.service->hasKnownUpdate());
    CHECK(h.service->state().latestVersion == "0.0.2");

    const auto saved = loadUpdateState(h.sys.statePath);
    CHECK(saved.has_value());

    h.sys.now += 5000;
    h.sys.http.setResult(fail("connection refused"));
    h.service->checkNow();
    CHECK(h.waitIdle());
    CHECK(h.service->state().phase == UpdatePhase::CheckFailed);
    CHECK(contains(h.service->state().error.en, "connection refused"));
    auto afterFailure = loadUpdateState(h.sys.statePath);
    CHECK(afterFailure.has_value());
    if (saved && afterFailure) {
        CHECK(afterFailure->lastSuccessMs == saved->lastSuccessMs);
        CHECK(afterFailure->latestVersion == saved->latestVersion);
    }

    h.sys.http.setResult(manifestFor("0.0.4"));
    h.service->checkNow();
    CHECK(h.waitIdle());
    CHECK(h.service->state().phase == UpdatePhase::Available);
    CHECK(h.service->state().error.en.empty() && h.service->state().error.zh.empty());
    CHECK(h.service->knownLatestVersion() == "0.0.4");
}

void testAutoFailureBackoff() {
    Harness h;
    h.showFirstFrame();
    h.sys.http.setResult(fail("offline"));
    h.sys.now += 30000;
    h.service->tick();
    CHECK(h.service->state().checking);
    CHECK(h.waitIdle());
    CHECK(h.sys.http.calls() == 1);
    // Automatic failures are silent: no error phase, no error text.
    CHECK(h.service->state().phase == UpdatePhase::Idle);
    CHECK(h.service->state().error.en.empty() && h.service->state().error.zh.empty());
    auto timeout = h.service->nextTimeoutMs();
    CHECK(timeout.has_value());
    if (timeout) CHECK(*timeout == 30LL * 60 * 1000);

    h.sys.now += 30LL * 60 * 1000 - 1;
    h.service->tick();
    CHECK(h.sys.http.calls() == 1);
    h.sys.now += 1;
    h.service->tick();
    CHECK(h.service->state().checking);
    CHECK(h.waitIdle());
    CHECK(h.sys.http.calls() == 2);
    timeout = h.service->nextTimeoutMs();
    CHECK(timeout.has_value());
    if (timeout) CHECK(*timeout == 60LL * 60 * 1000);

    // Keep failing until the backoff reaches the 24 h cap.
    for (int i = 0; i < 8; ++i) {
        const auto wait = h.service->nextTimeoutMs();
        CHECK(wait.has_value());
        if (!wait) break;
        h.sys.now += *wait;
        h.service->tick();
        CHECK(h.service->state().checking);
        CHECK(h.waitIdle());
    }
    timeout = h.service->nextTimeoutMs();
    CHECK(timeout.has_value());
    if (timeout) CHECK(*timeout == 24LL * 60 * 60 * 1000);

    // A manual check bypasses the backoff and success resets it.
    h.sys.http.setResult(manifestFor("0.0.3"));
    h.service->checkNow();
    CHECK(h.waitIdle());
    CHECK(h.service->state().phase == UpdatePhase::Available);
    timeout = h.service->nextTimeoutMs();
    CHECK(timeout.has_value());
    if (timeout) CHECK(*timeout == 24LL * 60 * 60 * 1000);
}

void testConfigDisablesAutoChecks() {
    Harness h;
    h.service->setConfig(false, kManifestUrl);
    h.showFirstFrame();
    CHECK(!h.service->nextTimeoutMs().has_value());
    h.sys.now += 24LL * 60 * 60 * 1000;
    h.service->tick();
    CHECK(h.sys.http.calls() == 0);

    h.sys.http.setResult(manifestFor("0.0.3"));
    h.service->checkNow();
    CHECK(h.waitIdle());
    CHECK(h.sys.http.calls() == 1);
    CHECK(h.service->state().phase == UpdatePhase::Available);
    CHECK(!h.service->nextTimeoutMs().has_value());

    h.service->setConfig(true, kManifestUrl);
    auto timeout = h.service->nextTimeoutMs();
    CHECK(timeout.has_value());
    if (timeout) CHECK(*timeout == 24LL * 60 * 60 * 1000);
}

void testPersistedResultAfterRestart() {
    Harness h;
    const std::int64_t now = h.sys.now;
    UpdateState state;
    state.lastSuccessMs = now - 1000;
    state.latestVersion = "0.0.3";
    state.pageUrl = "https://example.invalid/releases/tag/v0.0.3";
    state.notes = "persisted notes";
    CHECK(saveUpdateState(h.sys.statePath, state).has_value());

    // Recreate the service against the same state file.
    h.service.reset();
    h.service = std::make_unique<UpdateService>(
        std::make_unique<FakeHost>(h.sysPtr), "0.0.2",
        [&h](const UpdateUiState& value) { h.states.push_back(value); });
    h.service->setConfig(true, kManifestUrl);
    const UpdateUiState loaded = h.service->state();
    CHECK(loaded.phase == UpdatePhase::Available);
    CHECK(loaded.hasLastChecked);
    CHECK(loaded.lastCheckedMs == state.lastSuccessMs);
    CHECK(loaded.latestVersion == "0.0.3");
    CHECK(loaded.notes == "persisted notes");
    CHECK(h.service->hasKnownUpdate());
    CHECK(!h.service->nextTimeoutMs().has_value());

    h.showFirstFrame();
    auto timeout = h.service->nextTimeoutMs();
    CHECK(timeout.has_value());
    if (timeout) {
        CHECK(*timeout == 24LL * 60 * 60 * 1000 - 1000);
    }

    // A stale persisted check is due 30 s after the first frame.
    h.service.reset();
    state.lastSuccessMs = now - 25LL * 60 * 60 * 1000;
    CHECK(saveUpdateState(h.sys.statePath, state).has_value());
    h.service = std::make_unique<UpdateService>(
        std::make_unique<FakeHost>(h.sysPtr), "0.0.2",
        [&h](const UpdateUiState& value) { h.states.push_back(value); });
    h.service->setConfig(true, kManifestUrl);
    h.showFirstFrame();
    timeout = h.service->nextTimeoutMs();
    CHECK(timeout.has_value());
    if (timeout) CHECK(*timeout == 30000);

    // Corrupt state is ignored and treated as no state.
    {
        std::ofstream out(h.sys.statePath, std::ios::binary | std::ios::trunc);
        out << "garbage\n";
    }
    h.service.reset();
    h.service = std::make_unique<UpdateService>(
        std::make_unique<FakeHost>(h.sysPtr), "0.0.2",
        [&h](const UpdateUiState& value) { h.states.push_back(value); });
    h.service->setConfig(true, kManifestUrl);
    CHECK(h.service->state().phase == UpdatePhase::Idle);
    CHECK(!h.service->state().hasLastChecked);
}

void testSingleInFlight() {
    Harness h;
    h.showFirstFrame();
    h.sys.http.setBlock(true);
    h.sys.http.setResult(manifestFor("0.0.3"));
    h.service->checkNow();
    CHECK(h.sys.http.waitEntered());
    h.service->checkNow();
    h.service->checkNow();
    CHECK(h.sys.http.calls() == 1);
    h.sys.http.release();
    CHECK(h.waitIdle());
    CHECK(h.sys.http.calls() == 1);
    CHECK(h.service->state().phase == UpdatePhase::Available);
}

void testManualPromotesAutomaticCheck() {
    Harness h;
    h.showFirstFrame();
    h.sys.http.setBlock(true);
    h.sys.http.setResult(fail("offline"));
    h.sys.now += 30000;
    h.service->tick();  // starts the automatic check
    CHECK(h.service->state().checking);
    CHECK(h.sys.http.waitEntered());
    h.service->checkNow();  // promote the in-flight check to manual
    h.sys.http.release();
    CHECK(h.waitIdle());
    CHECK(h.sys.http.calls() == 1);
    CHECK(h.service->state().phase == UpdatePhase::CheckFailed);
    CHECK(contains(h.service->state().error.en, "offline"));
}

void testInstallEligibilityReasons() {
    auto checkAvailable = [](Harness& h) {
        h.sys.http.setResult(manifestFor("0.0.3"));
        h.service->checkNow();
        CHECK(h.waitIdle());
        CHECK(h.service->state().phase == UpdatePhase::Available);
    };
    {
        UpdateSystemInfo info;
        info.linuxHost = true;
        Harness h("0.0.2", info);
        checkAvailable(h);
        CHECK(h.service->state().installUi == UpdateInstallUi::Blocked);
        CHECK(contains(h.service->state().installBlockedReason.en,
                       "deb-installed"));
        CHECK(contains(h.service->state().installBlockedReason.zh, "deb"));
        h.service->downloadAndInstall();
        h.service->tick();
        CHECK(h.sys.http.downloadCalls() == 0);
        CHECK(h.service->state().phase == UpdatePhase::Available);
    }
    {
        Harness h;  // macOS host: no install entry at all.
        checkAvailable(h);
        CHECK(h.service->state().installUi == UpdateInstallUi::Hidden);
    }
    {
        UpdateSystemInfo info = eligibleInfo();
        info.distroVersion = "20.04";
        Harness h("0.0.2", info);
        checkAvailable(h);
        CHECK(h.service->state().installUi == UpdateInstallUi::Blocked);
        CHECK(contains(h.service->state().installBlockedReason.en, "22.04"));
        CHECK(contains(h.service->state().installBlockedReason.zh, "22.04"));
    }
    {
        UpdateSystemInfo info = eligibleInfo();
        info.distroId = "debian";
        Harness h("0.0.2", info);
        checkAvailable(h);
        CHECK(h.service->state().installUi == UpdateInstallUi::Blocked);
        CHECK(contains(h.service->state().installBlockedReason.en, "Ubuntu"));
        CHECK(contains(h.service->state().installBlockedReason.zh, "Ubuntu"));
    }
    {
        UpdateSystemInfo info = eligibleInfo();
        info.arch = "arm64";
        Harness h("0.0.2", info);
        checkAvailable(h);
        CHECK(h.service->state().installUi == UpdateInstallUi::Blocked);
        CHECK(contains(h.service->state().installBlockedReason.en, "amd64"));
    }
    {
        UpdateSystemInfo info = eligibleInfo();
        info.distroVersion = "24.04";
        Harness h("0.0.2", info);
        checkAvailable(h);
        CHECK(h.service->state().installUi == UpdateInstallUi::Blocked);
        CHECK(contains(h.service->state().installBlockedReason.en,
                       "no package"));
    }
    {
        Harness h("0.0.2", eligibleInfo());
        checkAvailable(h);
        CHECK(h.service->state().installUi == UpdateInstallUi::Available);
        CHECK(h.service->state().installBlockedReason.en == nullptr ||
              h.service->state().installBlockedReason.en[0] == '\0');
        CHECK(h.service->state().installBlockedReason.zh == nullptr ||
              h.service->state().installBlockedReason.zh[0] == '\0');
    }
}

void testInstallSuccessAndRestart() {
    auto run = [](bool explicitConfig) {
        UpdateSystemInfo info = eligibleInfo();
        info.configFromEnvironment = explicitConfig;
        if (explicitConfig) info.configPath = "/tmp/custom-popterm.toml";
        Harness h("0.0.2", info);
        h.showFirstFrame();
        const std::string content = "fake deb content";
        const std::string name = "popterm_0.0.3_amd64_ubuntu26.04.deb";
        h.sys.http.setResult(manifestWithAsset(
            "0.0.3", name, "https://example.invalid/pkg.deb", content));
        h.sys.http.setDownload(content);
        h.sys.installResult = 0;
        h.sys.restartResult = {};
        h.service->checkNow();
        CHECK(h.waitIdle());
        CHECK(h.service->state().phase == UpdatePhase::Available);
        CHECK(h.service->state().installUi == UpdateInstallUi::Available);
        h.service->downloadAndInstall();
        CHECK(h.waitInstallDone());
        CHECK(h.service->state().phase == UpdatePhase::UpToDate);
        CHECK(h.service->state().error.en.empty() && h.service->state().error.zh.empty());
        CHECK(h.sys.http.downloadCalls() == 1);
        CHECK(h.sys.http.lastDownloadUrl() ==
              "https://example.invalid/pkg.deb");
        const std::string expectedPath = h.sys.cacheDir + "/" + name;
        CHECK(h.sys.installCalls.size() == 1);
        if (!h.sys.installCalls.empty()) {
            CHECK(h.sys.installCalls[0] == expectedPath);
        }
        CHECK(!std::filesystem::exists(expectedPath));
        CHECK(h.sys.restarts.size() == 1);
        if (!h.sys.restarts.empty()) {
            CHECK(h.sys.restarts[0].executablePath == "/usr/bin/popterm");
            CHECK(h.sys.restarts[0].passConfig == explicitConfig);
            CHECK(h.sys.restarts[0].configPath == info.configPath);
        }
    };
    run(false);
    run(true);
}

void testInstallFailures() {
    auto prepare = [](Harness& h, const std::string& content) {
        h.showFirstFrame();
        h.sys.http.setResult(manifestWithAsset(
            "0.0.3", "popterm_0.0.3_amd64_ubuntu26.04.deb",
            "https://example.invalid/pkg.deb", content));
        h.service->checkNow();
        CHECK(h.waitIdle());
        CHECK(h.service->state().phase == UpdatePhase::Available);
    };

    // Download failure.
    {
        Harness h("0.0.2", eligibleInfo());
        prepare(h, "good bytes");
        h.sys.http.setDownload("", true, "connection refused");
        h.service->downloadAndInstall();
        CHECK(h.waitInstallDone());
        CHECK(h.service->state().phase == UpdatePhase::InstallFailed);
        CHECK(contains(h.service->state().error.en, "Download failed"));
        CHECK(contains(h.service->state().error.zh, "下载失败"));
        CHECK(h.sys.installCalls.empty());
        CHECK(h.sys.http.downloadCalls() == 1);
    }
    // Oversized download (more bytes than the manifest declares).
    {
        Harness h("0.0.2", eligibleInfo());
        prepare(h, "good bytes");
        h.sys.http.setDownload("good bytes plus extra");
        h.service->downloadAndInstall();
        CHECK(h.waitInstallDone());
        CHECK(h.service->state().phase == UpdatePhase::InstallFailed);
        CHECK(contains(h.service->state().error.en, "size limit"));
        CHECK(contains(h.service->state().error.zh, "下载失败"));
        CHECK(h.sys.installCalls.empty());
        CHECK(!std::filesystem::exists(
            h.sys.cacheDir + "/popterm_0.0.3_amd64_ubuntu26.04.deb"));
        CHECK(!std::filesystem::exists(
            h.sys.cacheDir + "/popterm_0.0.3_amd64_ubuntu26.04.deb.part"));
    }
    // sha256 mismatch deletes the file and never calls pkexec.
    {
        Harness h("0.0.2", eligibleInfo());
        prepare(h, "good bytes");
        h.sys.http.setDownload("evil bytes");
        h.service->downloadAndInstall();
        CHECK(h.waitInstallDone());
        CHECK(h.service->state().phase == UpdatePhase::InstallFailed);
        CHECK(contains(h.service->state().error.en, "sha256"));
        CHECK(contains(h.service->state().error.zh, "下载文件未通过 sha256 校验"));
        CHECK(h.sys.installCalls.empty());
        CHECK(h.service->state().installCommand.empty());
        CHECK(!std::filesystem::exists(
            h.sys.cacheDir + "/popterm_0.0.3_amd64_ubuntu26.04.deb"));
    }
    // Size mismatch (shorter body than the manifest size).
    {
        Harness h("0.0.2", eligibleInfo());
        prepare(h, "good bytes");
        h.sys.http.setDownload("short");
        h.service->downloadAndInstall();
        CHECK(h.waitInstallDone());
        CHECK(h.service->state().phase == UpdatePhase::InstallFailed);
        CHECK(contains(h.service->state().error.en, "size"));
        CHECK(contains(h.service->state().error.zh, "大小与清单不一致"));
        CHECK(h.sys.installCalls.empty());
    }
    // pkexec exit codes keep the deb and expose the manual command.
    for (const int code : {126, 127, 100}) {
        Harness h("0.0.2", eligibleInfo());
        prepare(h, "good bytes");
        h.sys.http.setDownload("good bytes");
        h.sys.installResult = code;
        h.service->downloadAndInstall();
        CHECK(h.waitInstallDone());
        CHECK(h.service->state().phase == UpdatePhase::InstallFailed);
        const std::string debPath =
            h.sys.cacheDir + "/popterm_0.0.3_amd64_ubuntu26.04.deb";
        CHECK(std::filesystem::exists(debPath));
        CHECK(h.service->state().installDebPath == debPath);
        CHECK(contains(h.service->state().installCommand,
                       "sudo apt install"));
        CHECK(contains(h.service->state().installCommand, debPath));
        if (code == 126) {
            CHECK(contains(h.service->state().error.en, "cancelled"));
            CHECK(contains(h.service->state().error.zh, "取消"));
        } else if (code == 127) {
            CHECK(contains(h.service->state().error.en, "not found"));
            CHECK(contains(h.service->state().error.zh, "未找到 pkexec"));
        } else {
            CHECK(contains(h.service->state().error.en, "status 100"));
            CHECK(contains(h.service->state().error.zh, "退出状态为 100"));
        }
    }
    // pkexec missing (spawn failure).
    {
        Harness h("0.0.2", eligibleInfo());
        prepare(h, "good bytes");
        h.sys.http.setDownload("good bytes");
        h.sys.installResult = fail("No such file");
        h.service->downloadAndInstall();
        CHECK(h.waitInstallDone());
        CHECK(h.service->state().phase == UpdatePhase::InstallFailed);
        CHECK(contains(h.service->state().error.en, "pkexec could not be started"));
        CHECK(contains(h.service->state().error.zh, "无法启动 pkexec"));
        CHECK(!h.service->state().installDebPath.empty());
    }
    // Installed but restart spawn failed.
    {
        Harness h("0.0.2", eligibleInfo());
        prepare(h, "good bytes");
        h.sys.http.setDownload("good bytes");
        h.sys.installResult = 0;
        h.sys.restartResult = fail("spawn failed");
        h.service->downloadAndInstall();
        CHECK(h.waitInstallDone());
        CHECK(h.service->state().phase == UpdatePhase::InstallFailed);
        CHECK(contains(h.service->state().error.en, "restart"));
        CHECK(contains(h.service->state().error.zh, "无法重启"));
        CHECK(h.service->state().installCommand == "popterm --restart");
    }
}

void testInstallProgressPhases() {
    Harness h("0.0.2", eligibleInfo());
    h.showFirstFrame();
    const std::string content = "good bytes";
    h.sys.http.setResult(manifestWithAsset(
        "0.0.3", "popterm_0.0.3_amd64_ubuntu26.04.deb",
        "https://example.invalid/pkg.deb", content));
    h.sys.http.setDownload(content);
    h.service->checkNow();
    CHECK(h.waitIdle());
    CHECK(h.service->state().phase == UpdatePhase::Available);

    h.sys.http.setBlockDownloadProgress(true);
    h.sys.blockInstall = true;
    h.service->downloadAndInstall();
    CHECK(h.sys.http.waitProgressEntered());
    bool sawHalfProgress = false;
    for (int i = 0; i < 2000; ++i) {
        h.service->tick();
        const UpdateUiState state = h.service->state();
        if (state.phase == UpdatePhase::Downloading &&
            state.downloadReceived == 5 && state.downloadTotal == 10) {
            sawHalfProgress = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(sawHalfProgress);
    h.sys.http.releaseProgress();
    CHECK(h.sys.waitInstallEntered());
    bool sawInstalling = false;
    for (int i = 0; i < 2000; ++i) {
        h.service->tick();
        if (h.service->state().phase == UpdatePhase::Installing) {
            sawInstalling = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(sawInstalling);
    h.sys.releaseInstall();
    CHECK(h.waitInstallDone());
    CHECK(h.service->state().phase == UpdatePhase::UpToDate);
}

void testPersistedAssetAfterRestart() {
    const std::string dir = makeTempDir();
    auto sysPtr = std::make_shared<FakeSystem>();
    FakeSystem& sys = *sysPtr;
    sys.statePath = dir + "/update-state";
    sys.cacheDir = dir + "/cache";
    sys.info = eligibleInfo();
    UpdateState saved;
    saved.lastSuccessMs = sys.now - 1000;
    saved.latestVersion = "0.0.3";
    saved.pageUrl = "https://example.invalid/releases/tag/v0.0.3";
    saved.asset.name = "popterm_0.0.3_amd64_ubuntu26.04.deb";
    saved.asset.url = "https://example.invalid/persisted.deb";
    saved.asset.sha256 = sha256Hex("persisted bytes");
    saved.asset.size = 15;
    CHECK(saveUpdateState(sys.statePath, saved).has_value());
    sys.http.setDownload("persisted bytes");
    sys.installResult = 0;
    auto service = std::make_unique<UpdateService>(
        std::make_unique<FakeHost>(sysPtr), "0.0.2",
        [](const UpdateUiState&) {});
    service->setConfig(true, kManifestUrl);
    for (int i = 0; i < 2000 && !service->systemInfoReady(); ++i) {
        service->tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    service->tick();
    CHECK(service->state().phase == UpdatePhase::Available);
    CHECK(service->state().installUi == UpdateInstallUi::Available);
    service->downloadAndInstall();
    for (int i = 0; i < 2000; ++i) {
        service->tick();
        if (service->state().phase == UpdatePhase::UpToDate) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(service->state().phase == UpdatePhase::UpToDate);
    CHECK(sys.http.downloadCalls() == 1);
    CHECK(sys.installCalls.size() == 1);
    CHECK(sys.restarts.size() == 1);
    service.reset();
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void testKnownResultSurvivesManualFailure() {
    Harness h("0.0.2", eligibleInfo());
    h.showFirstFrame();
    const std::string content = "0123456789";
    h.sys.http.setResult(manifestFor("0.0.3", "important notes"));
    h.sys.http.setDownload(content);
    h.service->checkNow();
    CHECK(h.waitIdle());
    CHECK(h.service->state().phase == UpdatePhase::Available);
    CHECK(h.service->state().installUi == UpdateInstallUi::Available);
    auto savedBefore = loadUpdateState(h.sys.statePath);
    CHECK(savedBefore.has_value());

    h.sys.now += 5000;
    h.sys.http.setResult(fail("connection refused"));
    h.service->checkNow();
    CHECK(h.waitIdle());
    const UpdateUiState failed = h.service->state();
    CHECK(failed.phase == UpdatePhase::Available);
    CHECK(failed.latestVersion == "0.0.3");
    CHECK(failed.notes == "important notes");
    CHECK(!failed.pageUrl.empty());
    CHECK(failed.installUi == UpdateInstallUi::Available);
    CHECK(contains(failed.error.en, "connection refused"));
    CHECK(contains(failed.error.zh, "connection refused"));
    CHECK(h.service->hasKnownUpdate());
    CHECK(h.service->knownLatestVersion() == "0.0.3");
    auto savedAfter = loadUpdateState(h.sys.statePath);
    CHECK(savedAfter.has_value());
    if (savedBefore && savedAfter) {
        CHECK(savedAfter->lastSuccessMs == savedBefore->lastSuccessMs);
        CHECK(savedAfter->latestVersion == savedBefore->latestVersion);
        CHECK(savedAfter->pageUrl == savedBefore->pageUrl);
        CHECK(savedAfter->asset.name == savedBefore->asset.name);
    }
    // The known update and download button remain usable after the failure.
    h.sys.installResult = 0;
    h.sys.restartResult = {};
    h.service->downloadAndInstall();
    CHECK(h.waitInstallDone());
    CHECK(h.service->state().phase == UpdatePhase::UpToDate);
    CHECK(h.service->state().error.en.empty());
}

void testProcessArgvBuilders() {
    const std::vector<std::string> install =
        pkexecInstallArgv("/tmp/popterm.deb");
    CHECK(install.size() == 5);
    if (install.size() == 5) {
        CHECK(install[0] == "/usr/bin/pkexec");
        CHECK(install[1] == "apt-get");
        CHECK(install[2] == "install");
        CHECK(install[3] == "-y");
        CHECK(install[4] == "/tmp/popterm.deb");
    }
    const std::vector<std::string> restart =
        restartArgv("/usr/bin/popterm", "/tmp/custom.toml", true);
    CHECK(restart.size() == 5);
    if (restart.size() == 5) {
        CHECK(restart[0] == "/usr/bin/popterm");
        CHECK(restart[1] == "--restart");
        CHECK(restart[2] == "--hide");
        CHECK(restart[3] == "--config");
        CHECK(restart[4] == "/tmp/custom.toml");
    }
    const std::vector<std::string> noConfig =
        restartArgv("/usr/bin/popterm", "", true);
    CHECK(noConfig.size() == 3);
    const std::vector<std::string> defaultConfig =
        restartArgv("/usr/bin/popterm", "/tmp/custom.toml", false);
    CHECK(defaultConfig.size() == 3);
}

void testProbeAfterCheckPersistsAsset() {
    auto sysPtr = std::make_shared<FakeSystem>();
    FakeSystem& sys = *sysPtr;
    const std::string dir = makeTempDir();
    sys.statePath = dir + "/update-state";
    sys.cacheDir = dir + "/cache";
    sys.info = eligibleInfo();
    sys.blockProbe = true;
    auto service = std::make_unique<UpdateService>(
        std::make_unique<FakeHost>(sysPtr), "0.0.2",
        [](const UpdateUiState&) {});
    service->setConfig(true, kManifestUrl);
    CHECK(sys.waitProbeEntered());

    sys.http.setResult(manifestFor("0.0.3"));
    service->checkNow();
    bool checkDone = false;
    for (int i = 0; i < 2000; ++i) {
        service->tick();
        if (!service->state().checking) {
            checkDone = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(checkDone);
    CHECK(service->state().phase == UpdatePhase::Available);
    CHECK(service->state().installUi != UpdateInstallUi::Available);
    auto beforeProbe = loadUpdateState(sys.statePath);
    CHECK(beforeProbe.has_value());
    if (beforeProbe) CHECK(beforeProbe->asset.name.empty());

    sys.releaseProbe();
    bool probeReady = false;
    for (int i = 0; i < 2000; ++i) {
        service->tick();
        if (service->systemInfoReady()) {
            probeReady = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(probeReady);
    service->tick();
    CHECK(service->state().installUi == UpdateInstallUi::Available);
    auto saved = loadUpdateState(sys.statePath);
    CHECK(saved.has_value());
    if (saved) {
        CHECK(saved->asset.name ==
              "popterm_0.0.3_amd64_ubuntu26.04.deb");
        CHECK(saved->asset.url == "https://example.invalid/a.deb");
    }

    // A restarted resident can install from the persisted asset without
    // waiting for another manifest fetch.
    service.reset();
    auto restarted = std::make_unique<UpdateService>(
        std::make_unique<FakeHost>(sysPtr), "0.0.2",
        [](const UpdateUiState&) {});
    restarted->setConfig(true, kManifestUrl);
    bool restartedReady = false;
    for (int i = 0; i < 2000; ++i) {
        restarted->tick();
        if (restarted->systemInfoReady()) {
            restartedReady = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(restartedReady);
    restarted->tick();
    CHECK(restarted->state().phase == UpdatePhase::Available);
    CHECK(restarted->state().installUi == UpdateInstallUi::Available);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

}  // namespace

int main() {
    testStateRoundTrip();
    testFirstFrameDelayAndAutoCheck();
    testManualUpToDateFailureAndRecovery();
    testAutoFailureBackoff();
    testConfigDisablesAutoChecks();
    testPersistedResultAfterRestart();
    testSingleInFlight();
    testManualPromotesAutomaticCheck();
    testInstallEligibilityReasons();
    testInstallSuccessAndRestart();
    testInstallFailures();
    testInstallProgressPhases();
    testPersistedAssetAfterRestart();
    testKnownResultSurvivesManualFailure();
    testProcessArgvBuilders();
    testProbeAfterCheckPersistsAsset();
    if (gFailures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", gFailures);
        return 1;
    }
    std::printf("update service tests passed\n");
    return 0;
}
