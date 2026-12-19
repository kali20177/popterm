// TerminalSession: creation order, output/exit flow, idempotent close and the
// failure path that must not leave a child behind.
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#include "app/TerminalSession.h"
#include "term/ChildReaper.h"
#include "term/IoThread.h"
#include "term/Pty.h"
#include "term/VTermEngine.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,   \
                         __LINE__, #cond);                                \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

constexpr int kCols = 40;
constexpr int kRows = 10;

TerminalSessionOptions shellOptions(std::string command) {
    TerminalSessionOptions options;
    options.pty.shell = "/bin/sh";
    options.pty.args = {"-c", std::move(command)};
    options.pty.cols = kCols;
    options.pty.rows = kRows;
    options.cols = kCols;
    options.rows = kRows;
    options.scrollbackBytes = 64 * 1024;
    options.cursorShape = 2;
    options.cursorBlink = false;
    return options;
}

bool waitForReap(Pty& pty, int* status, int timeoutMs) {
    for (int waited = 0; waited < timeoutMs; waited += 5) {
        const int code = pty.tryReap();
        if (code >= 0) {
            *status = code;
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

// True once the process has no children left: a reaped child is gone, an
// unreaped zombie would still show up here.
bool waitForNoChildren(int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeoutMs);
    for (;;) {
        int status = 0;
        errno = 0;
        const pid_t r = ::waitpid(-1, &status, WNOHANG);
        if (r == -1 && errno == ECHILD) return true;
        if (r > 0) return false;  // a child (possibly a zombie) was still there
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

struct PumpState {
    std::string output;
    bool exited = false;
};

// Mirrors the app's I/O pump: feed every chunk into the session, record that
// output arrived and note the hangup. Events are matched by the session's
// channel handle, not by its numeric id.
bool pumpUntilExit(IoThread& io, TerminalSession& session, PumpState* state,
                   int timeoutMs) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeoutMs);
    const IoThread::ChannelPtr channel = session.channel();
    for (;;) {
        io.pump(
            [&](const IoThread::ChannelPtr& eventChannel,
                std::string_view data) {
                if (eventChannel != channel) return;
                session.markGotOutput();
                session.feed(data);
                state->output.append(data);
            },
            [&](const IoThread::ChannelPtr& eventChannel, int) {
                if (eventChannel == channel) state->exited = true;
            });
        if (state->exited) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

// Platform + [input] mac_option_as_meta -> engine policy. macOS composes by
// default and switches to Meta when asked; every other host keeps the native
// encoding so the portable config key has no runtime effect there.
void testOptionKeyModeResolution() {
    using Mode = VTermEngine::OptionKeyMode;
    CHECK(resolveOptionKeyMode(false, false) == Mode::Native);
    CHECK(resolveOptionKeyMode(false, true) == Mode::Native);
    CHECK(resolveOptionKeyMode(true, false) == Mode::MacCompose);
    CHECK(resolveOptionKeyMode(true, true) == Mode::MacMeta);

    // A default-constructed session option keeps the engine's current policy.
    CHECK(TerminalSessionOptions{}.optionKeyMode == Mode::Native);
}

void testCreateFeedExitAndIdempotentClose() {
    IoThread io;
    CHECK(io.start());

    auto created = TerminalSession::create(
        1, 1, shellOptions("printf hello; exit 7"), io);
    CHECK(created.has_value());
    if (!created) {
        io.stop();
        return;
    }
    std::unique_ptr<TerminalSession> session = std::move(*created);

    CHECK(session->id() == 1);
    CHECK(session->number() == 1);
    CHECK(session->pty().fd() >= 0);
    CHECK(session->pty().pid() > 0);
    CHECK(session->channel() != nullptr);
    CHECK(session->channel()->id() == session->id());
    CHECK(session->channel()->live());
    // Keep a copy: close() drops the session's own handle.
    const IoThread::ChannelPtr handle = session->channel();
    CHECK(!session->gotOutput());
    CHECK(session->title().empty());
    CHECK(session->engine().cols() == kCols);
    CHECK(session->engine().rows() == kRows);

    PumpState state;
    CHECK(pumpUntilExit(io, *session, &state, 5000));
    CHECK(state.output.find("hello") != std::string::npos);
    CHECK(session->gotOutput());
    CHECK(session->engine().toUtf8(0, 0, 4, 0) == "hello");

    // The exit event only says "hung up"; the real code comes from the reap.
    int status = -1;
    CHECK(waitForReap(session->pty(), &status, 2000));
    CHECK(status == 7);
    CHECK(session->pty().pid() == -1);

    session->close();
    session->close();  // idempotent: no second shutdown/detach/signal
    CHECK(session->channel() == nullptr);
    CHECK(!handle->live());
    CHECK(session->pty().fd() == -1);
    CHECK(session->pty().pid() == -1);
    CHECK(waitForNoChildren(1000));

    io.stop();
}

// A prewarmed shell starts on a provisional 10x3 grid. Some prompt output
// (zsh's PROMPT_SP) is laid out for that width; parse it before shrinking to
// the real grid, or the line wraps and leaves a reverse `%` cell on row 0.
void testDrainPendingOutputBeforeResize() {
    IoThread io;  // deliberately not started: this is the prewarm path
    TerminalSessionOptions options = shellOptions(
        "sleep 0.05; printf '\\033[7m%%\\033[27m         \\r\\r"
        "\\033[Jok'");
    options.pty.cols = options.cols = 10;
    options.pty.rows = options.rows = 3;
    auto created = TerminalSession::create(12, 1, options, io);
    CHECK(created.has_value());
    if (!created) return;
    std::unique_ptr<TerminalSession> session = std::move(*created);

    size_t drained = 0;
    bool firstOutput = false;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(2);
    while (drained == 0 &&
           std::chrono::steady_clock::now() < deadline) {
        const TerminalSession::DrainResult result =
            session->drainPendingOutput();
        drained = result.bytes;
        if (drained > 0) firstOutput = result.firstOutput;
        if (drained == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    CHECK(drained > 0);
    CHECK(firstOutput);
    CHECK(session->gotOutput());
    CHECK(!session->drainPendingOutput().firstOutput);

    CHECK(session->resize(8, 3));
    const Cell first = session->engine().cell(0, 0);
    CHECK((first.flags & kCellReverse) == 0);
    CHECK(session->engine().toUtf8(0, 0, 2, 0) == "ok");
    CHECK(session->engine().toUtf8(0, 1, 8, 1).find_first_not_of(' ') ==
          std::string::npos);

    session->close();
    CHECK(waitForNoChildren(1000));
}

void testCreateWithMissingShellFails() {
    IoThread io;
    CHECK(io.start());

    TerminalSessionOptions options = shellOptions("true");
    options.pty.shell = "/nonexistent/popterm-test-shell";
    auto created = TerminalSession::create(2, 2, options, io);
    CHECK(!created.has_value());
    if (!created) CHECK(!created.error().message.empty());

    // The factory must not leave a child (or a registered session) behind.
    CHECK(waitForNoChildren(1000));

    io.stop();
}

// The inheritance order: the shell's own process directory, then its last
// OSC 7 report, then nothing. A candidate that is not an existing directory is
// skipped instead of being passed to the PTY.
void testInheritedDirectoryPriority() {
    CHECK(resolveInheritedDirectory("/tmp", "/") == "/tmp");
    CHECK(resolveInheritedDirectory("", "/tmp") == "/tmp");
    // A vanished directory falls through to the next source.
    CHECK(resolveInheritedDirectory("/nonexistent/popterm-cwd", "/tmp") ==
          "/tmp");
    // A regular file is not a directory.
    CHECK(resolveInheritedDirectory("/dev/null", "/tmp") == "/tmp");
    CHECK(resolveInheritedDirectory("/tmp", "/dev/null") == "/tmp");
    CHECK(resolveInheritedDirectory("/nonexistent/popterm-cwd", "/dev/null")
              .empty());
    CHECK(resolveInheritedDirectory("", "").empty());
}

// The inherited directory reaches the child: start `pwd -P` in a directory
// and compare the physical path it reports. An empty directory must leave the
// PTY on its $HOME fallback.
void testSessionStartsWithInheritedCwd() {
    IoThread io;
    CHECK(io.start());

    // Runs `pwd -P` in `cwd` and returns what it printed, empty on failure.
    const auto printedCwd = [&io](int id, const std::string& cwd) {
        TerminalSessionOptions options = shellOptions("pwd -P");
        options.pty.cwd = cwd;
        auto created = TerminalSession::create(id, 1, options, io);
        if (!created) return std::string{};
        std::unique_ptr<TerminalSession> session = std::move(*created);
        PumpState state;
        const bool exited = pumpUntilExit(io, *session, &state, 5000);
        session->close();
        if (!exited) return std::string{};
        // The PTY turns the trailing newline into CRLF.
        while (!state.output.empty() &&
               (state.output.back() == '\n' || state.output.back() == '\r')) {
            state.output.pop_back();
        }
        return state.output;
    };

    std::error_code ec;
    const std::filesystem::path directory =
        std::filesystem::temp_directory_path(ec);
    CHECK(!ec);
    if (ec) {
        io.stop();
        return;
    }
    const std::filesystem::path expected =
        std::filesystem::canonical(directory, ec);
    CHECK(!ec);
    const std::string actual = printedCwd(9, directory.string());
    if (actual != expected.string()) {
        std::fprintf(stderr, "session cwd: expected \"%s\", got \"%s\"\n",
                     expected.string().c_str(), actual.c_str());
        ++gFailures;
    }

    // Nothing inherited: the PTY starts the shell in $HOME.
    if (const char* home = std::getenv("HOME"); home && home[0] != '\0') {
        std::error_code homeEc;
        const std::filesystem::path homePath =
            std::filesystem::canonical(home, homeEc);
        if (!homeEc) {
            const std::string homeActual = printedCwd(10, {});
            if (homeActual != homePath.string()) {
                std::fprintf(stderr,
                             "session cwd fallback: expected \"%s\", got "
                             "\"%s\"\n",
                             homePath.string().c_str(), homeActual.c_str());
                ++gFailures;
            }
        }
    }

    CHECK(waitForNoChildren(1000));
    io.stop();
}

void testTitleAndNumberAccessors() {
    IoThread io;
    CHECK(io.start());

    auto created = TerminalSession::create(7, 3, shellOptions("exit 0"), io);
    CHECK(created.has_value());
    if (!created) {
        io.stop();
        return;
    }
    std::unique_ptr<TerminalSession> session = std::move(*created);

    CHECK(session->id() == 7);
    CHECK(session->number() == 3);
    CHECK(session->title().empty());

    // OSC 2 sets the engine title; the session copies it like syncTitle().
    session->feed("\x1b]2;build logs\x07");
    CHECK(session->engine().title() == "build logs");
    session->setTitle(session->engine().title());
    CHECK(session->title() == "build logs");

    session->setTitle("override");
    CHECK(session->title() == "override");

    session->close();
    CHECK(session->channel() == nullptr);
    CHECK(session->pty().fd() == -1);

    io.stop();
}

}  // namespace

int main(int argc, char** argv) {
    // A binary that links Pty must dispatch the spawn helper: the helper is
    // this same executable re-executed to acquire a controlling terminal.
    if (isPtyHelperInvocation(argc, argv)) return runPtyHelper(argc, argv);

    ChildReaper::instance().start();

    testOptionKeyModeResolution();
    testInheritedDirectoryPriority();
    testSessionStartsWithInheritedCwd();
    testCreateFeedExitAndIdempotentClose();
    testDrainPendingOutputBeforeResize();
    testCreateWithMissingShellFails();
    testTitleAndNumberAccessors();

    ChildReaper::instance().stop();

    if (gFailures != 0) {
        std::fprintf(stderr, "%d session check(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("session: all checks passed\n");
    return EXIT_SUCCESS;
}
