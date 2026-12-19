// One terminal session: the shell process, its PTY, the screen engine and the
// I/O-thread registration that connects them.
//
// Creating and tearing down those three pieces has one correct order; keeping
// it in one aggregate means App only decides when a session exists, never how
// its parts are wired.
#pragma once

#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "core/Result.h"
#include "term/IoThread.h"
#include "term/Pty.h"
#include "term/VTermEngine.h"

namespace pt {

// Platform + [input] mac_option_as_meta -> engine policy. `macOS` is passed in
// instead of read from a macro so the mapping is testable on any host and the
// terminal layer never sees a platform check.
VTermEngine::OptionKeyMode resolveOptionKeyMode(bool macOS, bool optionAsMeta);

// Directory a new tab/pane starts in. `processCwd` (the focused shell's own
// directory, read from the process table) wins over `osc7` (the shell's last
// OSC 7 report); a candidate that is not an existing directory is skipped, so
// a stale report or a deleted directory never reaches the PTY. Both empty
// means "do not inherit": the PTY falls back to $HOME.
std::string resolveInheritedDirectory(const std::string& processCwd,
                                      const std::string& osc7);

struct TerminalSessionOptions {
    PtyOptions pty;
    int cols = 80;
    int rows = 24;
    int scrollbackBytes = 8 * 1024 * 1024;
    int cursorShape = 1;  // 1 = block, 2 = underline, 3 = bar
    bool cursorBlink = true;
    // How the engine encodes Option/Alt combinations. The app picks this from
    // the platform and mac_option_as_meta; the engine stays platform-free.
    VTermEngine::OptionKeyMode optionKeyMode =
        VTermEngine::OptionKeyMode::Native;
    // OSC 52 hooks and policy. The hooks are re-injected after engine init
    // (shutdown clears them); the app owns the SDL clipboard access.
    VTermEngine::ClipboardWriteFn clipboardWrite;
    VTermEngine::ClipboardReadFn clipboardRead;
    Osc52Mode osc52Mode = Osc52Mode::Write;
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

    // Registration handle for this session's master fd. Identity-based: the
    // app matches I/O events against it instead of the numeric id.
    const IoThread::ChannelPtr& channel() const { return channel_; }

    Pty& pty() { return pty_; }
    const Pty& pty() const { return pty_; }

    VTermEngine& engine();
    const VTermEngine& engine() const;

    bool gotOutput() const { return gotOutput_; }
    void markGotOutput() { gotOutput_ = true; }

    const std::string& title() const { return title_; }
    void setTitle(std::string title) { title_ = std::move(title); }

    void feed(std::string_view bytes);

    // Result of one drainPendingOutput() call: how many bytes were fed, and
    // whether this call was the transition from no output to gotOutput().
    struct DrainResult {
        size_t bytes = 0;
        bool firstOutput = false;
    };

    // Reads bytes already buffered in the PTY master and feeds them to the
    // engine without going through IoThread. Only safe while the I/O thread
    // is not polling this session; the prewarmed first shell uses it to parse
    // output produced at the provisional grid before the real grid resize.
    DrainResult drainPendingOutput();

    // Retries input queued by a write() that hit EAGAIN. Returns true when
    // nothing is pending. Called once per UI loop turn; an empty queue is one
    // comparison and no syscall.
    bool flushWrites();

    // Resizes the screen engine and the PTY together; the order is part of the
    // session invariant. Returns false if the PTY resize failed (the engine is
    // still resized so the grid and the renderer stay consistent).
    bool resize(int cols, int rows);

private:
    TerminalSession(int id, int number);

    // Engine output callback: never silently ignores a rejected write.
    void writeInput(std::string_view bytes);

    int id_ = 0;
    int number_ = 1;
    Pty pty_;
    std::unique_ptr<VTermEngine> engine_;
    IoThread* io_ = nullptr;  // non-owning; outlives the session
    // Set by create(); cleared by close() after detaching from the I/O thread.
    // Routing uses this handle, never id_.
    IoThread::ChannelPtr channel_;
    std::string title_;       // last OSC 0/2 title, empty until the shell sets one
    bool gotOutput_ = false;
    bool closed_ = false;
    // Rate limit for the "pty rejected input" warning. A dead or overfull pty
    // would otherwise log once per key event.
    bool writeWarned_ = false;
    std::chrono::steady_clock::time_point lastWriteWarn_{};
};

}  // namespace pt
