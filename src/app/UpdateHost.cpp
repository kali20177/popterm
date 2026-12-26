#include "app/UpdateHost.h"

#include <SDL3/SDL.h>

#if defined(__linux__)
#include <fcntl.h>
#include <spawn.h>
#include <sys/utsname.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "app/Config.h"
#include "app/UpdateState.h"
#include "core/Log.h"
#include "term/ChildReaper.h"

#if defined(__linux__)
extern char** environ;
#endif

namespace pt {
namespace {

std::string readFileText(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

std::string trim(std::string_view text) {
    while (!text.empty() &&
           (text.front() == ' ' || text.front() == '\t' ||
            text.front() == '\r' || text.front() == '\n')) {
        text.remove_prefix(1);
    }
    while (!text.empty() &&
           (text.back() == ' ' || text.back() == '\t' ||
            text.back() == '\r' || text.back() == '\n')) {
        text.remove_suffix(1);
    }
    return std::string(text);
}

std::string unquote(std::string text) {
    if (text.size() >= 2 &&
        ((text.front() == '"' && text.back() == '"') ||
         (text.front() == '\'' && text.back() == '\''))) {
        return text.substr(1, text.size() - 2);
    }
    return text;
}

struct OsRelease {
    std::string id;
    std::string versionId;
};

OsRelease readOsRelease() {
    std::string content = readFileText("/etc/os-release");
    if (content.empty()) content = readFileText("/usr/lib/os-release");
    OsRelease release;
    std::size_t start = 0;
    while (start < content.size()) {
        std::size_t end = content.find('\n', start);
        if (end == std::string::npos) end = content.size();
        std::string line = trim(std::string_view(content).substr(
            start, end - start));
        start = end + 1;
        if (line.empty() || line.front() == '#') continue;
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trim(std::string_view(line).substr(0, eq));
        const std::string value =
            unquote(trim(std::string_view(line).substr(eq + 1)));
        if (key == "ID") release.id = value;
        if (key == "VERSION_ID") release.versionId = value;
    }
    return release;
}

std::string readExecutablePath() {
#if defined(__linux__)
    std::vector<char> buffer(256);
    for (;;) {
        const ssize_t size =
            ::readlink("/proc/self/exe", buffer.data(), buffer.size());
        if (size <= 0) return {};
        if (static_cast<std::size_t>(size) < buffer.size()) {
            return std::string(buffer.data(), static_cast<std::size_t>(size));
        }
        if (buffer.size() >= 65536) return {};
        buffer.resize(std::min<std::size_t>(buffer.size() * 2, 65536));
    }
#else
    return {};
#endif
}

std::string readArch() {
#if defined(__linux__)
    utsname info{};
    if (::uname(&info) != 0) return {};
    const std::string machine(info.machine);
    if (machine == "x86_64") return "amd64";
    if (machine == "aarch64" || machine == "arm64") return "arm64";
    return machine;
#else
    return {};
#endif
}

bool dpkgOwnsExecutable(const std::string& executablePath) {
#if defined(__linux__)
    if (executablePath.empty()) return false;
    const std::string status = readFileText("/var/lib/dpkg/status");
    bool installed = false;
    std::size_t start = 0;
    while (start < status.size()) {
        std::size_t end = status.find("\n\n", start);
        if (end == std::string::npos) end = status.size();
        const std::string_view paragraph(status.data() + start, end - start);
        bool packageMatch = false;
        bool statusMatch = false;
        std::size_t lineStart = 0;
        while (lineStart < paragraph.size()) {
            std::size_t lineEnd = paragraph.find('\n', lineStart);
            if (lineEnd == std::string_view::npos) {
                lineEnd = paragraph.size();
            }
            const std::string line =
                trim(paragraph.substr(lineStart, lineEnd - lineStart));
            if (line == "Package: popterm") packageMatch = true;
            if (line == "Status: install ok installed") statusMatch = true;
            lineStart = lineEnd + 1;
        }
        if (packageMatch && statusMatch) {
            installed = true;
            break;
        }
        start = end + 2;
    }
    if (!installed) return false;

    std::error_code ec;
    const std::filesystem::path infoDir("/var/lib/dpkg/info");
    for (std::filesystem::directory_iterator it(infoDir, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::string name = it->path().filename().string();
        if (!name.starts_with("popterm") || !name.ends_with(".list")) continue;
        std::ifstream list(it->path(), std::ios::binary);
        std::string line;
        while (std::getline(list, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line == executablePath) return true;
        }
    }
    return false;
#else
    (void)executablePath;
    return false;
#endif
}

class SystemUpdateHost final : public UpdateHost {
public:
    SystemUpdateHost() : http_(createHttpClient()) {}

    bool ready() const { return http_ != nullptr; }

    HttpClient& http() override { return *http_; }

    std::int64_t nowMs() const override {
        using namespace std::chrono;
        return duration_cast<milliseconds>(
                   system_clock::now().time_since_epoch())
            .count();
    }

    std::string statePath() const override { return defaultUpdateStatePath(); }
    std::string cacheDir() const override { return defaultUpdateCacheDir(); }

    Result<void> openUrl(std::string_view url) override {
        const std::string target(url);
        if (!SDL_OpenURL(target.c_str())) {
            return fail("cannot open URL");
        }
        return {};
    }

    UpdateSystemInfo systemInfo() const override {
        UpdateSystemInfo info;
#if defined(__linux__)
        info.linuxHost = true;
#endif
        const OsRelease release = readOsRelease();
        info.distroId = release.id;
        info.distroVersion = release.versionId;
        info.arch = readArch();
        info.executablePath = readExecutablePath();
        info.dpkgInstalled = dpkgOwnsExecutable(info.executablePath);
        info.configPath = Config::defaultPath();
        const char* explicitConfig = std::getenv("POPTERM_CONFIG");
        info.configFromEnvironment =
            explicitConfig != nullptr && *explicitConfig != '\0';
        return info;
    }

    Result<int> installDeb(const std::string& debPath) override {
#if defined(__linux__)
        if (debPath.empty()) return fail("empty package path");
        posix_spawn_file_actions_t actions;
        int rc = ::posix_spawn_file_actions_init(&actions);
        if (rc != 0) return fail(std::strerror(rc), rc);
        ::posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null",
                                           O_RDONLY, 0);
        ::posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO,
                                           "/dev/null", O_WRONLY, 0);
        ::posix_spawn_file_actions_addopen(&actions, STDERR_FILENO,
                                           "/dev/null", O_WRONLY, 0);
        std::vector<std::string> args = pkexecInstallArgv(debPath);
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (std::string& arg : args) argv.push_back(arg.data());
        argv.push_back(nullptr);
        pid_t pid = 0;
        rc = ::posix_spawn(&pid, args[0].c_str(), &actions, nullptr,
                           argv.data(), environ);
        ::posix_spawn_file_actions_destroy(&actions);
        if (rc != 0) return fail(std::strerror(rc), rc);
        int exitCode = -1;
        for (;;) {
            const int status = ChildReaper::instance().takeStatus(pid);
            if (status >= 0) {
                exitCode = status;
                break;
            }
            ::usleep(20000);
        }
        if (exitCode != 0) {
            logWarn("update: pkexec apt-get install exited {}", exitCode);
        }
        return exitCode;
#else
        (void)debPath;
        return fail("not supported on this platform");
#endif
    }

    Result<void> spawnRestart(const std::string& executablePath,
                              const std::string& configPath,
                              bool passConfig) override {
#if defined(__linux__)
        if (executablePath.empty()) return fail("no installed executable path");
        std::vector<std::string> args =
            restartArgv(executablePath, configPath, passConfig);
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (std::string& arg : args) argv.push_back(arg.data());
        argv.push_back(nullptr);
        pid_t pid = 0;
        const int rc = ::posix_spawn(&pid, args[0].c_str(), nullptr, nullptr,
                                     argv.data(), environ);
        if (rc != 0) {
            logWarn("update: cannot start restarted binary: {}",
                    std::strerror(rc));
            return fail(std::strerror(rc), rc);
        }
        logInfo("update: started {} --restart --hide{}", args[0].c_str(),
                passConfig && !configPath.empty() ? " --config ..." : "");
        return {};
#else
        (void)executablePath;
        (void)configPath;
        (void)passConfig;
        return fail("not supported on this platform");
#endif
    }

private:
    std::unique_ptr<HttpClient> http_;
};

}  // namespace

std::vector<std::string> pkexecInstallArgv(const std::string& debPath) {
    return {"/usr/bin/pkexec", "apt-get", "install", "-y", debPath};
}

std::vector<std::string> restartArgv(const std::string& executablePath,
                                     const std::string& configPath,
                                     bool passConfig) {
    std::vector<std::string> argv = {executablePath, "--restart", "--hide"};
    if (passConfig && !configPath.empty()) {
        argv.push_back("--config");
        argv.push_back(configPath);
    }
    return argv;
}

std::unique_ptr<UpdateHost> createUpdateHost() {
    auto host = std::make_unique<SystemUpdateHost>();
    if (!host->ready()) {
        logWarn("update: HTTP client unavailable");
        return nullptr;
    }
    return host;
}

}  // namespace pt
