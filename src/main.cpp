#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#include "app/App.h"
#include "app/SingleInstance.h"
#include "core/Log.h"

namespace {

constexpr const char* kVersion = "popterm 0.1.0";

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
        "  --version        print version\n"
        "  --help           this help\n"
        "\n"
        "Environment:\n"
        "  POPTERM_CONFIG   config file path override\n"
        "  POPTERM_LOG      log level: 0=error 1=warn 2=info 3=debug\n");
}

}  // namespace

int main(int argc, char** argv) {
    std::string command;
    bool initialShow = false;
    bool restart = false;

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

    const std::string socketPath = pt::SingleInstance::defaultPath();

    // A rebuilt binary cannot replace a running instance in place (the old
    // process keeps its mapped image), so --restart asks the old one to exit
    // and then starts this binary as the new resident.
    if (restart) {
        pt::SingleInstance::sendCommand(socketPath, "quit");
        for (int i = 0; i < 100 && pt::SingleInstance::probe(socketPath); ++i) {
            usleep(20 * 1000);
        }
        command.clear();
    }

    // Reuse an existing instance for every command, including the first
    // launch of --toggle / --show.
    if (!command.empty()) {
        if (pt::SingleInstance::sendCommand(socketPath, command)) return 0;
        if (command == "hide" || command == "reload" || command == "quit") {
            // Nothing running: nothing to do.
            return 0;
        }
    }

    pt::App app;
    if (command == "settings") return app.run("settings");
    return app.run(initialShow ? "show" : "");
}
