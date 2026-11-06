#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/App.h"
#include "app/Config.h"
#include "app/SingleInstance.h"
#include "core/Log.h"
#include "core/ThemeIO.h"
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
        "  --settings       open the settings panel\n"
        "  --reload         reload config in the running instance\n"
        "  --quit           quit the running instance\n"
        "  --import-theme <file>  import an Alacritty / Windows Terminal /\n"
        "                   iTerm2 theme into the config and reload\n"
        "  --scheme <name>  pick one scheme from a multi-scheme settings.json\n"
        "  --version        print version\n"
        "  --help           this help\n"
        "\n"
        "Environment:\n"
        "  POPTERM_CONFIG   config file path override\n"
        "  POPTERM_LOG      log level: 0=error 1=warn 2=info 3=debug\n");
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
    pt::ThemeScheme scheme;
    std::string err;
    if (!pt::loadThemeFile(themePath, schemeName, &scheme, &err)) {
        std::fprintf(stderr, "popterm: %s\n", err.c_str());
        return 1;
    }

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
    if (!pt::Config::patchFile(configPath, updates, &err)) {
        std::fprintf(stderr, "popterm: cannot update %s: %s\n",
                     configPath.c_str(), err.c_str());
        return 1;
    }

    const std::string socket = pt::SingleInstance::defaultPath();
    const bool reloadAccepted =
        pt::SingleInstance::probe(socket) &&
        pt::SingleInstance::sendCommand(socket, "reload");
    const std::string label = scheme.name.empty() ? themePath : scheme.name;
    // A resident launched with a different --config cannot see this file; the
    // message names the patched path so that mismatch is visible.
    std::printf("popterm: imported '%s' into %s%s\n", label.c_str(),
                configPath.c_str(),
                reloadAccepted
                    ? " (reloaded)"
                    : " (not reloaded; a running instance must use the same "
                      "--config to see it)");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    // Must run before anything else (argument parsing, logging, SDL): this is
    // a fresh process spawned by a running popterm to acquire a controlling
    // terminal for one shell.
    if (pt::isPtyHelperInvocation(argc, argv)) {
        return pt::runPtyHelper(argc, argv);
    }

    std::string command;
    std::string importPath;
    std::string schemeName;
    bool importRequested = false;
    bool initialShow = false;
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
        } else if (a == "--show") {
            command = "show";
            initialShow = true;
        } else if (a == "--hide") {
            command = "hide";
        } else if (a == "--settings") {
            command = "settings";
            initialShow = true;
        } else if (a == "--reload") {
            command = "reload";
        } else if (a == "--restart") {
            restart = true;
            initialShow = true;
        } else if (a == "--quit") {
            command = "quit";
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

    if (importRequested) {
        if (importPath.empty()) {
            std::fprintf(stderr,
                         "popterm: --import-theme requires a non-empty file "
                         "path\n");
            return 2;
        }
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
        // speaks an older protocol: ask `hello` first and refuse on a missing
        // or different version. `quit` and `hide` stay ungated so an old
        // daemon can still be shut down or hidden.
        const bool handshake = command == "show" || command == "toggle" ||
                               command == "settings" || command == "reload";
        if (handshake && pt::SingleInstance::probe(socketPath)) {
            std::string version;
            int protocol = 0;
            if (!pt::SingleInstance::queryProtocol(socketPath, &version,
                                                   &protocol) ||
                protocol != pt::SingleInstance::kProtocolVersion) {
                std::fprintf(stderr,
                             "popterm: running instance is %s (protocol %d); "
                             "run popterm --restart\n",
                             version.empty() ? "unknown" : version.c_str(),
                             protocol);
                return 1;
            }
        }
        if (pt::SingleInstance::sendCommand(socketPath, command)) return 0;
        if (command == "hide" || command == "reload" || command == "quit") {
            // Nothing running: nothing to do.
            return 0;
        }
    }

    // Start the child reaper before the first shell exists: every shell is
    // reaped and torn down on this thread, never on the UI thread.
    pt::ChildReaper::instance().start();

    pt::App app;
    if (command == "settings") return app.run("settings");
    return app.run(initialShow ? "show" : "");
}
