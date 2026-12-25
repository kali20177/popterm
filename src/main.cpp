#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/Activation.h"
#include "app/App.h"
#include "app/Config.h"
#include "app/SingleInstance.h"
#include "app/UpdateCheck.h"
#include "core/Bench.h"
#include "core/Log.h"
#include "core/ProcessName.h"
#include "core/ThemeIO.h"
#include "platform/HttpClient.h"
#include "term/ChildReaper.h"
#include "term/Pty.h"

namespace {

// The only version string in the binary; CMake injects POPTERM_VERSION from
// project(VERSION ...), so a release bump is one line in CMakeLists.txt.
constexpr const char* kVersion = "popterm " POPTERM_VERSION;

void printUsage() {
    std::printf(
        "Usage: popterm [options]\n"
        "\n"
        "  (no option)      start (or reuse) the resident instance\n"
        "  --toggle         toggle visibility of the running instance\n"
        "  --show           show the running instance\n"
        "  --hide           hide the running instance\n"
        "  --restart        quit the running instance and start this binary\n"
        "                   (add --hide to start the new instance hidden)\n"
        "  --settings       open the settings panel\n"
        "  --reload         reload config in the running instance\n"
        "  --quit           quit the running instance\n"
        "  --import-theme <file>  import an Alacritty / Windows Terminal /\n"
        "                   iTerm2 theme into the config and reload\n"
        "  --scheme <name>  pick one scheme from a multi-scheme settings.json\n"
        "  --config <path>  use this config file (same as POPTERM_CONFIG)\n"
        "  --log-level <n>  log level: 0=error 1=warn 2=info 3=debug\n"
        "  --check-update   check for a newer release and print it\n"
        "  --version        print version\n"
        "  --help, -h       this help\n"
        "\n"
        "Environment:\n"
        "  POPTERM_CONFIG   config file path override\n"
        "  POPTERM_LOG      log level: 0=error 1=warn 2=info 3=debug\n"
        "  POPTERM_LOG_FILE log file path; 'none' disables it. Default:\n"
        "                   ~/Library/Logs/popterm/popterm.log on macOS,\n"
        "                   ${XDG_STATE_HOME:-~/.local/state}/popterm/"
        "popterm.log\n"
        "                   on Linux\n"
        "  POPTERM_XWAYLAND  Linux only: set to 1 to prefer the X11\n"
        "                   (XWayland) driver, falling back to Wayland\n"
        "                   when XWayland is unavailable\n");
}

// Opens the persistent sink for the long-lived paths (the resident instance
// and --import-theme). Short-lived IPC clients and --version/--help must not
// create or rotate the log file.
void openLogFile() {
    const std::string path = pt::logResolvePath();
    if (path.empty()) {
        pt::logInfo("file logging disabled (POPTERM_LOG_FILE=none or HOME "
                    "unset)");
        return;
    }
    if (auto opened = pt::logSetFile(path); !opened) {
        pt::logWarn("{}", opened.error().message);
        return;
    }
    pt::logInfo("log file: {}", path);
}

std::string hexColor(const pt::Color& color, const pt::Theme& theme) {
    const uint32_t rgb = theme.resolve(color);
    char buffer[16];
    std::snprintf(buffer, sizeof(buffer), "\"#%02x%02x%02x\"",
                  static_cast<unsigned>((rgb >> 16) & 0xFF),
                  static_cast<unsigned>((rgb >> 8) & 0xFF),
                  static_cast<unsigned>(rgb & 0xFF));
    return buffer;
}

// Writes a self-contained [theme] block (four base colours + 16-colour
// palette) so the imported scheme no longer depends on the source file.
int importTheme(const std::string& themePath, const std::string& schemeName) {
    auto loaded = pt::loadThemeFile(themePath, schemeName);
    if (!loaded) {
        pt::logError("theme: cannot load {}: {}", themePath,
                     loaded.error().message);
        std::fprintf(stderr, "popterm: %s\n",
                     loaded.error().message.c_str());
        return 1;
    }
    const pt::ThemeScheme& scheme = *loaded;

    std::string palette = "[";
    for (int i = 0; i < 16; ++i) {
        if (i != 0) palette += ", ";
        palette += hexColor(scheme.theme.palette[i], scheme.theme);
    }
    palette += "]";

    const std::string configPath = pt::Config::defaultPath();
    const std::vector<std::pair<std::string, std::string>> updates = {
        {"theme.name", "\"\""},
        {"theme.file", "\"\""},
        {"theme.background", hexColor(scheme.theme.defaultBg, scheme.theme)},
        {"theme.foreground", hexColor(scheme.theme.defaultFg, scheme.theme)},
        {"theme.cursor", hexColor(scheme.theme.cursor, scheme.theme)},
        {"theme.selection", hexColor(scheme.theme.selection, scheme.theme)},
        {"theme.palette", palette},
    };
    if (auto patched = pt::Config::patchFile(configPath, updates); !patched) {
        pt::logError("theme: cannot update {}: {}", configPath,
                     patched.error().message);
        std::fprintf(stderr, "popterm: cannot update %s: %s\n",
                     configPath.c_str(), patched.error().message.c_str());
        return 1;
    }

    const std::string socket = pt::SingleInstance::defaultPath();
    const std::string label = scheme.name.empty() ? themePath : scheme.name;
    pt::logInfo("theme: imported '{}' into {}", label, configPath);

    // Decide before sending anything. A resident started with a different
    // --config would reload its own file and silently discard this import, so
    // the pre-flight names both paths instead of sending a pointless reload.
    const pt::ImportReloadDecision decision =
        pt::SingleInstance::importReloadDecision(socket, configPath);
    switch (decision.action) {
    case pt::ImportReload::ConfigMismatch:
        std::printf("popterm: imported '%s' into %s; running instance uses "
                    "%s; run popterm --restart --config %s (or patch the "
                    "daemon's file) to load it\n",
                    label.c_str(), configPath.c_str(),
                    decision.daemonConfigPath.c_str(), configPath.c_str());
        return 0;
    case pt::ImportReload::Incompatible:
        // The import succeeded; only the live reload is impossible. The
        // protocol number is the daemon's, not this binary's.
        std::printf("popterm: imported '%s' into %s; running instance is %s "
                    "(protocol %d); run popterm --restart to load it\n",
                    label.c_str(), configPath.c_str(),
                    decision.version.empty() ? "unknown"
                                             : decision.version.c_str(),
                    decision.protocol);
        return 0;
    case pt::ImportReload::NoInstance:
        std::printf("popterm: imported '%s' into %s (not reloaded; a running "
                    "instance must use the same --config to see it)\n",
                    label.c_str(), configPath.c_str());
        return 0;
    case pt::ImportReload::Reload:
        break;
    }

    std::string version;
    int protocol = 0;
    const pt::SendOutcome outcome = pt::SingleInstance::sendCompatibleCommand(
        socket, "reload", &version, &protocol);
    switch (outcome) {
    case pt::SendOutcome::Sent:
        std::printf("popterm: imported '%s' into %s (reloaded)\n",
                    label.c_str(), configPath.c_str());
        break;
    case pt::SendOutcome::Incompatible:
        // The import succeeded; only the live reload is impossible. The
        // protocol number is the daemon's, not this binary's.
        std::printf("popterm: imported '%s' into %s; running instance is %s "
                    "(protocol %d); run popterm --restart to load it\n",
                    label.c_str(), configPath.c_str(),
                    version.empty() ? "unknown" : version.c_str(), protocol);
        break;
    case pt::SendOutcome::Failed:
        std::printf("popterm: imported '%s' into %s (not reloaded; sending "
                    "the reload command failed)\n",
                    label.c_str(), configPath.c_str());
        break;
    case pt::SendOutcome::NoInstance:
        std::printf("popterm: imported '%s' into %s (not reloaded; a running "
                    "instance must use the same --config to see it)\n",
                    label.c_str(), configPath.c_str());
        break;
    }
    return 0;
}

int checkUpdatesCli() {
    // The CLI contract is one summary per line on stdout, or a single
    // `update check failed:` line on stderr. Config loading logs INFO/WARN
    // diagnostics on stderr; keep them out of this short-lived command.
    pt::logSetLevel(0);
    auto loaded = pt::Config::loadReadOnly(pt::Config::defaultPath());
    if (!loaded) {
        std::fprintf(stderr, "popterm: update check failed: %s\n",
                     loaded.error().message.c_str());
        return 1;
    }
    if (loaded->warnings.find("update.url") != std::string::npos) {
        std::fprintf(stderr, "popterm: update check failed: %s\n",
                     loaded->warnings.c_str());
        return 1;
    }
    auto manifestUrl = pt::resolveUpdateManifestUrl(loaded->config);
    if (!manifestUrl) {
        std::fprintf(stderr, "popterm: update check failed: %s\n",
                     manifestUrl.error().message.c_str());
        return 1;
    }
    auto http = pt::createHttpClient();
    if (!http) {
        std::fprintf(stderr,
                     "popterm: update check failed: cannot initialize HTTP "
                     "client\n");
        return 1;
    }
    auto result =
        pt::checkForUpdates(POPTERM_VERSION, *manifestUrl, *http);
    if (!result) {
        std::fprintf(stderr, "popterm: update check failed: %s\n",
                     result.error().message.c_str());
        return 1;
    }
    const std::string output = pt::formatUpdateCheckOutput(*result);
    std::fwrite(output.data(), 1, output.size(), stdout);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    // First statement in main(): the cold-start benchmark measures from here,
    // so the dynamic loader and early libc work have already happened and are
    // excluded. It only reads the environment when POPTERM_BENCH is set; the
    // PTY helper records the timestamp too but never logs it.
    pt::benchMarkProcessStart();

    // Must run before anything else (argument parsing, logging, SDL): this is
    // a fresh process spawned by a running popterm to acquire a controlling
    // terminal for one shell.
    if (pt::isPtyHelperInvocation(argc, argv)) {
        pt::setProcessName("popterm:helper");
        pt::setCurrentThreadName("popterm:helper");
        return pt::runPtyHelper(argc, argv);
    }

    // Keep the process name exactly "popterm": scripts and killall use it.
    // On Linux the main thread's comm *is* that name, so it must not get the
    // ":main" suffix that the other threads use. macOS reads the visible
    // process name from the bundle, so naming the main thread is free there.
    pt::setProcessName("popterm");
#if defined(__APPLE__)
    pt::setCurrentThreadName("popterm:main");
#endif

    std::string command;
    std::string importPath;
    std::string schemeName;
    bool importRequested = false;
    bool checkUpdate = false;
    bool initialShow = false;
    bool hideRequested = false;
    bool restart = false;

    auto missingValue = [](const char* flag) {
        std::fprintf(stderr, "popterm: %s requires a value\n", flag);
        return 2;
    };

    for (int i = 1; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--toggle") {
            command = "toggle";
            initialShow = true;
            hideRequested = false;
        } else if (a == "--show") {
            command = "show";
            initialShow = true;
            hideRequested = false;
        } else if (a == "--hide") {
            command = "hide";
            initialShow = false;
            hideRequested = true;
        } else if (a == "--settings") {
            command = "settings";
            initialShow = true;
            hideRequested = false;
        } else if (a == "--reload") {
            command = "reload";
        } else if (a == "--restart") {
            restart = true;
            initialShow = true;
        } else if (a == "--quit") {
            command = "quit";
        } else if (a == "--check-update") {
            checkUpdate = true;
        } else if (a == "--version") {
            std::printf("%s\n", kVersion);
            return 0;
        } else if (a == "--help" || a == "-h") {
            printUsage();
            return 0;
        } else if (a == "--config" && i + 1 < argc) {
            setenv("POPTERM_CONFIG", argv[++i], 1);
        } else if (a == "--import-theme") {
            if (i + 1 >= argc ||
                std::string_view(argv[i + 1]).rfind("--", 0) == 0) {
                return missingValue("--import-theme");
            }
            importRequested = true;
            importPath = argv[++i];
        } else if (a == "--scheme") {
            if (i + 1 >= argc ||
                std::string_view(argv[i + 1]).rfind("--", 0) == 0) {
                return missingValue("--scheme");
            }
            schemeName = argv[++i];
        } else if (a == "--log-level" && i + 1 < argc) {
            pt::logSetLevel(std::atoi(argv[++i]));
        } else {
            std::fprintf(stderr, "popterm: unknown argument: %.*s\n",
                         int(a.size()), a.data());
            printUsage();
            return 2;
        }
    }

    if (const char* level = std::getenv("POPTERM_LOG")) {
        pt::logSetLevel(std::atoi(level));
    }

    if (checkUpdate) {
        return checkUpdatesCli();
    }

    if (importRequested) {
        if (importPath.empty()) {
            std::fprintf(stderr,
                         "popterm: --import-theme requires a non-empty file "
                         "path\n");
            return 2;
        }
        openLogFile();
        return importTheme(importPath, schemeName);
    }

    const std::string socketPath = pt::SingleInstance::defaultPath();

    // A rebuilt binary cannot replace a running instance in place (the old
    // process keeps its mapped image), so --restart asks the old one to exit
    // and then starts this binary as the new resident.
    if (restart) {
        pt::SingleInstance::sendCommand(socketPath, "quit");
        for (int i = 0; i < 100 && pt::SingleInstance::probe(socketPath); ++i) {
            usleep(20 * 1000);
        }
        if (pt::SingleInstance::probe(socketPath)) {
            std::fprintf(stderr,
                         "popterm: old instance did not exit; refusing to "
                         "start a second daemon\n");
            return 1;
        }
    }

    // Reuse an existing instance for every command, including the first
    // launch of --toggle / --show. After --restart the command belongs to this
    // new process (e.g. --restart --settings must still open the panel).
    if (!restart && !command.empty()) {
        // A newly built binary must never push new commands into a daemon that
        // speaks an older protocol: sendCompatibleCommand() asks `hello` first
        // and refuses on a missing or different version. `quit` and `hide`
        // stay ungated so an old daemon can still be shut down or hidden.
        const bool gated = command == "show" || command == "toggle" ||
                           command == "settings" || command == "reload";
        if (gated) {
            // A shortcut launcher puts the compositor's activation token in
            // XDG_ACTIVATION_TOKEN. Forward it only with commands that may
            // show a window; an empty token is not written to the socket.
            std::string activationToken;
            if (pt::commandShowsWindow(command)) {
                activationToken =
                    pt::SingleInstance::activationTokenFromEnvironment();
            }
            std::string version;
            int protocol = 0;
            switch (pt::SingleInstance::sendCompatibleCommand(
                socketPath, command, &version, &protocol, nullptr,
                activationToken)) {
            case pt::SendOutcome::Sent:
                return 0;
            case pt::SendOutcome::Incompatible:
                std::fprintf(stderr,
                             "popterm: running instance is %s (protocol %d); "
                             "run popterm --restart\n",
                             version.empty() ? "unknown" : version.c_str(),
                             protocol);
                return 1;
            case pt::SendOutcome::NoInstance:
            case pt::SendOutcome::Failed:
                // Nothing accepted the command. `reload` has no local work to
                // do; show/toggle/settings fall through and start a new
                // instance exactly as before.
                if (command == "reload") return 0;
                break;
            }
        } else if (pt::SingleInstance::sendCommand(socketPath, command)) {
            return 0;
        } else if (command == "hide" || command == "quit") {
            // Nothing running: nothing to do.
            return 0;
        }
    }

    // popterm applies activation tokens itself through xdg_activation_v1.
    // SDL 3.4's Wayland backend also consumes XDG_ACTIVATION_TOKEN inside
    // Wayland_ShowWindow and would apply it to the first window it maps (the
    // popup behind --settings). Consume the variable here for every cold start
    // so SDL never sees it; only a display command may use the token.
    if (hideRequested) initialShow = false;
    const std::string environmentToken =
        pt::SingleInstance::takeActivationTokenFromEnvironment();
    const std::string initialActivationToken =
        initialShow || pt::commandShowsWindow(command) ? environmentToken
                                                       : std::string{};

    // Start the child reaper before the first shell exists: every shell is
    // reaped and torn down on this thread, never on the UI thread.
    openLogFile();
    pt::logInfo("{} starting", kVersion);
    pt::ChildReaper::instance().start();

    pt::App app;
    if (command == "settings") {
        return app.run("settings", initialActivationToken);
    }
    return app.run(initialShow ? "show" : "", initialActivationToken);
}
