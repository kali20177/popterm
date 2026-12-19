#include "app/TerminalSession.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <utility>

#include "core/Log.h"
#include "term/IoThread.h"
#include "term/VTermEngine.h"

namespace pt {

VTermEngine::OptionKeyMode resolveOptionKeyMode(bool macOS, bool optionAsMeta) {
    if (!macOS) return VTermEngine::OptionKeyMode::Native;
    return optionAsMeta ? VTermEngine::OptionKeyMode::MacMeta
                        : VTermEngine::OptionKeyMode::MacCompose;
}

std::string resolveInheritedDirectory(const std::string& processCwd,
                                      const std::string& osc7) {
    // filesystem with an error_code: a directory that vanished between the
    // report and the spawn is a normal race, never an exception.
    const auto usable = [](const std::string& path) {
        if (path.empty()) return false;
        std::error_code ec;
        return std::filesystem::is_directory(path, ec);
    };
    if (usable(processCwd)) return processCwd;
    if (usable(osc7)) return osc7;
    return {};
}

TerminalSession::TerminalSession(int id, int number)
    : id_(id), number_(number) {}

TerminalSession::~TerminalSession() { close(); }

Result<std::unique_ptr<TerminalSession>> TerminalSession::create(
    int id, int number, const TerminalSessionOptions& options, IoThread& io) {
    auto session = std::unique_ptr<TerminalSession>(
        new TerminalSession(id, number));
    session->io_ = &io;

    auto spawned = session->pty_.spawn(options.pty);
    if (!spawned) return std::unexpected(std::move(spawned.error()));

    session->engine_ = std::make_unique<VTermEngine>();
    TerminalSession* self = session.get();
    std::string err;
    if (!session->engine_->init(
            options.cols, options.rows,
            [self](std::string_view bytes) { self->writeInput(bytes); },
            &err)) {
        session->close();
        return fail("terminal engine init failed: " + err);
    }

    session->engine_->setOptionKeyMode(options.optionKeyMode);
    session->engine_->setScrollbackLimit(
        static_cast<size_t>(std::max(0, options.scrollbackBytes)));
    session->engine_->setCursorDefaults(options.cursorShape,
                                        options.cursorBlink);
    // init() starts with a shutdown that clears the hooks, so they must be
    // attached after it rather than before.
    session->engine_->setClipboardHooks(options.clipboardWrite,
                                        options.clipboardRead);
    session->engine_->setOsc52Mode(options.osc52Mode);

    if (!session->pty_.resize(options.cols, options.rows)) {
        session->close();
        return fail("pty resize to " + std::to_string(options.cols) + "x" +
                    std::to_string(options.rows) + " failed");
    }

    auto added = io.addSession(id, session->pty_.fd());
    if (!added) {
        session->close();
        return std::unexpected(std::move(added.error()));
    }
    session->channel_ = std::move(*added);
    return session;
}

void TerminalSession::close() {
    if (closed_) return;
    closed_ = true;
    logDebug("session {}: closing", id_);
    // Order matters: stop parsing before the I/O thread can hand out more
    // bytes, then detach, then hang up the shell. pty_.terminate() hands the
    // child to the reaper, so no zombie is left behind.
    if (engine_) engine_->shutdown();
    if (io_ && channel_) io_->removeSession(channel_);
    channel_.reset();
    pty_.terminate();
}

VTermEngine& TerminalSession::engine() { return *engine_; }

const VTermEngine& TerminalSession::engine() const { return *engine_; }

void TerminalSession::feed(std::string_view bytes) {
    if (engine_) engine_->feed(bytes);
}

TerminalSession::DrainResult TerminalSession::drainPendingOutput() {
    if (!engine_ || pty_.fd() < 0) return {};
    size_t total = 0;
    std::array<char, 64 * 1024> buffer{};
    for (;;) {
        const ssize_t n = ::read(pty_.fd(), buffer.data(), buffer.size());
        if (n > 0) {
            engine_->feed(std::string_view(buffer.data(),
                                           static_cast<size_t>(n)));
            total += static_cast<size_t>(n);
            if (total >= 1024 * 1024) break;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    DrainResult result;
    result.bytes = total;
    if (total > 0) {
        result.firstOutput = !gotOutput_;
        gotOutput_ = true;
    }
    return result;
}

void TerminalSession::writeInput(std::string_view bytes) {
    if (pty_.write(bytes)) return;
    // Pty logs the low-level reason (queue overflow or a hard error); this is
    // the session-level view, rate-limited so a dead pty cannot flood the log
    // from every key event.
    const auto now = std::chrono::steady_clock::now();
    if (writeWarned_ && now - lastWriteWarn_ < std::chrono::seconds(5)) {
        return;
    }
    writeWarned_ = true;
    lastWriteWarn_ = now;
    logWarn("terminal {}: pty rejected input ({} bytes); input may be lost",
            id_, bytes.size());
}

bool TerminalSession::flushWrites() { return pty_.flushPending(); }

bool TerminalSession::resize(int cols, int rows) {
    if (!engine_) return false;
    if (engine_->cols() != cols || engine_->rows() != rows) {
        logDebug("session {}: resize {}x{}", id_, cols, rows);
    }
    engine_->resize(cols, rows);
    return pty_.resize(cols, rows);
}

}  // namespace pt
