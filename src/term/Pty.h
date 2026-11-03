// PTY + child process management (POSIX: macOS and Linux).
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace pt {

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

    // Closes the master, sends SIGHUP to the child/process group, waits a
    // short bounded grace and escalates to SIGKILL, then reaps the child.
    // Never blocks the UI for more than a fraction of a second; safe to call
    // on an already-exited or already-reaped child.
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
