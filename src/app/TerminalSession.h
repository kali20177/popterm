// One terminal session: the shell process, its PTY, the screen engine and the
// I/O-thread registration that connects them.
//
// Creating and tearing down those three pieces has one correct order; keeping
// it in one aggregate means App only decides when a session exists, never how
// its parts are wired.
#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "core/Result.h"
#include "term/Pty.h"

namespace pt {

class IoThread;
class VTermEngine;

struct TerminalSessionOptions {
    PtyOptions pty;
    int cols = 80;
    int rows = 24;
    int scrollbackBytes = 8 * 1024 * 1024;
    int cursorShape = 1;  // 1 = block, 2 = underline, 3 = bar
    bool cursorBlink = true;
};

class TerminalSession final {
public:
    ~TerminalSession();

    TerminalSession(const TerminalSession&) = delete;
    TerminalSession& operator=(const TerminalSession&) = delete;
    TerminalSession(TerminalSession&&) = delete;
    TerminalSession& operator=(TerminalSession&&) = delete;

    // Spawns the shell, initialises the engine (its write callback feeds the
    // PTY), applies the scrollback/cursor defaults, resizes the PTY to the
    // requested grid and attaches the master to `io`. On failure everything
    // created so far is torn down and the Error is returned.
    static Result<std::unique_ptr<TerminalSession>> create(
        int id, int number, const TerminalSessionOptions& options, IoThread& io);

    // Idempotent, ordered teardown: engine shutdown, detach from the I/O
    // thread, then hang up and reap the shell.
    void close();

    int id() const { return id_; }
    int number() const { return number_; }

    Pty& pty() { return pty_; }
    const Pty& pty() const { return pty_; }

    VTermEngine& engine();
    const VTermEngine& engine() const;

    bool gotOutput() const { return gotOutput_; }
    void markGotOutput() { gotOutput_ = true; }

    const std::string& title() const { return title_; }
    void setTitle(std::string title) { title_ = std::move(title); }

    void feed(std::string_view bytes);

    // Resizes the screen engine and the PTY together; the order is part of the
    // session invariant. Returns false if the PTY resize failed (the engine is
    // still resized so the grid and the renderer stay consistent).
    bool resize(int cols, int rows);

private:
    TerminalSession(int id, int number);

    int id_ = 0;
    int number_ = 1;
    Pty pty_;
    std::unique_ptr<VTermEngine> engine_;
    IoThread* io_ = nullptr;  // non-owning; outlives the session
    std::string title_;       // last OSC 0/2 title, empty until the shell sets one
    bool gotOutput_ = false;
    bool closed_ = false;
};

}  // namespace pt
