// External capabilities the update service needs from the resident process.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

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

struct InstallCommandResult {
    bool started = false;
    int exitCode = -1;
    std::string error;
};

class UpdateHost {
public:
    virtual ~UpdateHost() = default;

    virtual HttpClient& http() = 0;
    virtual std::int64_t nowMs() const = 0;
    virtual std::string statePath() const = 0;
    virtual std::string cacheDir() const = 0;
    virtual bool openUrl(std::string_view url) = 0;

    virtual UpdateSystemInfo systemInfo() const = 0;
    // Runs `pkexec apt-get install -y <debPath>` and returns its exit status.
    virtual InstallCommandResult installDeb(const std::string& debPath) = 0;
    // Starts the installed binary with --restart (and --config when needed).
    virtual bool spawnRestart(const std::string& executablePath,
                              const std::string& configPath,
                              bool passConfig) = 0;
};

// Production host: libcurl/NSURLSession transport, system clock, platform
// state/cache paths and SDL_OpenURL.
std::unique_ptr<UpdateHost> createUpdateHost();

}  // namespace pt
