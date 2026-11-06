#include "app/TerminalSession.h"

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "term/IoThread.h"
#include "term/VTermEngine.h"

namespace pt {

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
            [self](std::string_view bytes) { self->pty_.write(bytes); },
            &err)) {
        session->close();
        return fail("terminal engine init failed: " + err);
    }

    session->engine_->setScrollbackLimit(
        static_cast<size_t>(std::max(0, options.scrollbackBytes)));
    session->engine_->setCursorDefaults(options.cursorShape,
                                        options.cursorBlink);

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
    return session;
}

void TerminalSession::close() {
    if (closed_) return;
    closed_ = true;
    // Order matters: stop parsing before the I/O thread can hand out more
    // bytes, then detach, then hang up the shell. pty_.terminate() hands the
    // child to the reaper, so no zombie is left behind.
    if (engine_) engine_->shutdown();
    if (io_) io_->removeSession(id_);
    pty_.terminate();
}

VTermEngine& TerminalSession::engine() { return *engine_; }

const VTermEngine& TerminalSession::engine() const { return *engine_; }

void TerminalSession::feed(std::string_view bytes) {
    if (engine_) engine_->feed(bytes);
}

bool TerminalSession::resize(int cols, int rows) {
    if (!engine_) return false;
    engine_->resize(cols, rows);
    return pty_.resize(cols, rows);
}

}  // namespace pt
