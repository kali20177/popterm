// Central child-process reaper.
//
// A dedicated thread collects exit statuses with waitpid(-1) and reaps every
// child off the UI thread. SIGCHLD is left at its default disposition: the
// thread wakes on a self-pipe and polls on a short tick, so no signal mask has
// to be blocked in the app or inherited by spawned shells. A shell teardown is
// fire-and-forget: SIGHUP now, SIGKILL after a short grace.
#pragma once

#include <cstdint>

namespace pt {

class ChildReaper {
public:
    static ChildReaper& instance();

    // Starts the reaper thread. Idempotent; call it once during startup (or
    // let Pty::spawn() start it lazily).
    void start();

    // SIGHUP the child and its process group now; SIGKILL both after the
    // grace period if they are still alive. Never blocks.
    void terminate(int pid);

    // Exit code (0-255, or 128+signal) once the child was reaped; -1 while it
    // is still running. Consumes the entry. When the status has not reached
    // the reaper yet, this performs one non-blocking waitpid(WNOHANG); it
    // never waits, and the reaper thread remains the primary waiter.
    int takeStatus(int pid);

    // Number of children reaped since start(). Diagnostics/tests.
    uint64_t reapedCount() const;

    // Gives pending SIGKILLs their grace (bounded), force-kills anything left,
    // reaps it and joins the thread. Idempotent; used at shutdown.
    void stop();

private:
    ChildReaper();
    ~ChildReaper();
    ChildReaper(const ChildReaper&) = delete;
    ChildReaper& operator=(const ChildReaper&) = delete;

    struct Impl;
    Impl* impl_;
};

}  // namespace pt
