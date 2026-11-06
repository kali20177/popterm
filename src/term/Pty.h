// PTY + child process management (POSIX: macOS and Linux).
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace pt {

// Internal re-exec helper used to create a controlling terminal without
// fork(): posix_spawn() runs `popterm --pty-helper <slave> <cwd> <exe> -- ...`,
// and that fresh process calls setsid() before opening the slave. main() must
// dispatch this before any other startup work.
bool isPtyHelperInvocation(int argc, char** argv);
int runPtyHelper(int argc, char** argv);

struct PtyOptions {
    std::string shell;                     // empty -> $SHELL or /bin/sh
    std::vector<std::string> args;         // extra args after the shell
    std::string cwd;                       // empty -> $HOME
    int cols = 80;
    int rows = 24;
    // Extra environment variables ("KEY=VALUE").
    std::vector<std::string> env;
};

class Pty {
public:
    Pty() = default;
    ~Pty();

    Pty(const Pty&) = delete;
    Pty& operator=(const Pty&) = delete;

    bool spawn(const PtyOptions& options, std::string* err);
    void close();

    // Closes the master and hands the child to ChildReaper: SIGHUP now,
    // SIGKILL after a short grace, reaped off the UI thread. Returns
    // immediately; safe on an already-exited or already-reaped child.
    void terminate();

    int fd() const { return master_; }
    int pid() const { return pid_; }
    bool valid() const { return master_ >= 0; }

    bool write(std::string_view bytes);
    bool resize(int cols, int rows);

    // Non-blocking reap. Returns -1 while the child is still alive.
    int tryReap();

private:
    int master_ = -1;
    int pid_ = -1;
};

}  // namespace pt
