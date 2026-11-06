// A binary that deliberately omits the --pty-helper dispatch. When it spawns a
// PTY, the helper re-executes this same binary; the child sees
// POPTERM_PTY_HELPER_DEPTH and Pty::spawn() must fail with a clear recursion
// error instead of spawning another helper forever. The child records that
// failure in a marker file so the parent can assert it happened.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "term/ChildReaper.h"
#include "term/Pty.h"

namespace {

pt::PtyOptions shellOptions() {
    pt::PtyOptions options;
    options.shell = "/bin/sh";
    options.args = {"-c", "true"};
    options.cols = 40;
    options.rows = 10;
    return options;
}

}  // namespace

int main(int, char**) {
    // Deliberately no isPtyHelperInvocation()/runPtyHelper() dispatch here.
    const char* marker = std::getenv("POPTERM_NODISPATCH_MARKER");
    pt::ChildReaper::instance().start();

    if (marker == nullptr) {
        // Outer run: export the marker, then spawn. The helper copy inherits
        // it and writes it when the recursion guard fires.
        char path[] = "/tmp/popterm-nodispatch-XXXXXX";
        const int fd = ::mkstemp(path);
        if (fd < 0) return 1;
        ::close(fd);
        ::unlink(path);
        ::setenv("POPTERM_NODISPATCH_MARKER", path, 1);

        pt::Pty pty;
        auto spawned = pty.spawn(shellOptions());
        if (spawned) {
            pty.terminate();
            ::unlink(path);
            std::fprintf(stderr, "nodispatch: spawn unexpectedly succeeded\n");
            return 2;
        }
        const std::string err = spawned.error().message;
        const bool fired = ::access(path, F_OK) == 0;
        ::unlink(path);
        std::printf("nodispatch: %s (%s)\n",
                    fired ? "recursion guard fired" : "guard did not fire",
                    err.c_str());
        return fired ? 0 : 1;
    }

    // Helper-copy run: spawn must be refused before it creates a grandchild.
    pt::Pty pty;
    auto spawned = pty.spawn(shellOptions());
    if (spawned) {
        pty.terminate();
        return 2;
    }
    const std::string err = spawned.error().message;
    if (err.find("recursion") == std::string::npos) {
        std::fprintf(stderr, "nodispatch: unexpected error: %s\n", err.c_str());
        return 1;
    }
    FILE* file = std::fopen(marker, "w");
    if (!file) return 1;
    std::fputs("guard fired\n", file);
    std::fclose(file);
    return 0;
}
