// Event-driven wake source for the main loop.
//
// SDL's wait only knows about SDL's own queue. The IPC socket, the I/O
// thread's wake pipe and the platform hotkey/tray descriptors live outside
// it, so a small waiter thread polls them while the main thread sleeps in
// SDL_WaitEvent(). A readiness signal is just a callback (the app pushes a
// user SDL event), which wakes SDL_WaitEvent immediately.
//
// The watched descriptors are not owned. Before closing a descriptor that was
// watched, the caller must call relax(), which returns only after the worker
// is no longer inside poll().
#pragma once

#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "core/Result.h"

namespace pt {

class EventWake {
public:
    struct WatchFd {
        int fd = -1;
        bool read = false;
        bool write = false;
    };

    using SignalFn = std::function<void()>;

    EventWake();
    ~EventWake();

    EventWake(const EventWake&) = delete;
    EventWake& operator=(const EventWake&) = delete;

    // Creates the control pipe and starts the waiter thread. The signal
    // callback runs on the waiter thread and must be safe from any thread.
    Result<void> start(SignalFn signal);
    void stop();

    // Replaces the set of descriptors to watch for the next wait. Safe to call
    // while the worker is idle or watching a previous set.
    void watch(std::span<const WatchFd> fds);

    // Stops watching and waits until no poll() on a watched descriptor is in
    // flight. Called after SDL_WaitEvent() returns and before processing or
    // closing any external source.
    void relax();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
