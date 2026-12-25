// External capabilities the update service needs from the resident process.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "platform/HttpClient.h"

namespace pt {

struct UpdateSystemInfo {
    bool linuxHost = false;
    bool dpkgInstalled = false;
    std::string distroId;
    std::string distroVersion;
    std::string arch;
    std::string executablePath;
    std::string configPath;
    bool configFromEnvironment = false;
};

class UpdateHost {
public:
    virtual ~UpdateHost() = default;

    virtual HttpClient& http() = 0;
    virtual std::int64_t nowMs() const = 0;
    virtual std::string statePath() const = 0;
    virtual std::string cacheDir() const = 0;
    virtual Result<void> openUrl(std::string_view url) = 0;

    virtual UpdateSystemInfo systemInfo() const = 0;
    // Runs `pkexec apt-get install -y <debPath>` and returns its exit status.
    virtual Result<int> installDeb(const std::string& debPath) = 0;
    // Starts the installed binary with --restart --hide (and --config when
    // needed) so the new resident stays silent.
    virtual Result<void> spawnRestart(const std::string& executablePath,
                                      const std::string& configPath,
                                      bool passConfig) = 0;
};

// Exact argv used by the production host. Exposed so tests can verify the
// privileged install command and the hidden restart arguments without
// spawning pkexec or a real popterm process.
std::vector<std::string> pkexecInstallArgv(const std::string& debPath);
std::vector<std::string> restartArgv(const std::string& executablePath,
                                     const std::string& configPath,
                                     bool passConfig);

// Production host: libcurl/NSURLSession transport, system clock, platform
// state/cache paths and SDL_OpenURL.
std::unique_ptr<UpdateHost> createUpdateHost();

}  // namespace pt
