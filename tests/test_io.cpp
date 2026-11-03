// IoThread ownership and removal semantics: the thread dups every fd, and a
// removed session must never receive data that arrives afterwards.
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "term/IoThread.h"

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

struct Received {
    std::map<int, std::string> data;
    std::vector<int> exits;
};

void pumpInto(IoThread& io, Received& out) {
    io.pump(
        [&out](int id, std::string_view chunk) { out.data[id] += chunk; },
        [&out](int id, int) { out.exits.push_back(id); });
}

bool waitFor(IoThread& io,
             Received& out,
             const std::function<bool(const Received&)>& predicate,
             int timeoutMs = 2000) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeoutMs);
    for (;;) {
        pumpInto(io, out);
        if (predicate(out)) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

bool makePipe(int fds[2]) { return ::pipe(fds) == 0; }

// The thread owns a dup: closing the caller's copy must not stop delivery.
void testDupOwnership() {
    IoThread io;
    std::string err;
    CHECK(io.start(&err));

    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));
    io.addSession(1, fds[0]);
    ::close(fds[0]);  // IoThread keeps its own duplicate

    CHECK(::write(fds[1], "hello", 5) == 5);
    Received got;
    const bool delivered = waitFor(io, got, [](const Received& r) {
        auto it = r.data.find(1);
        return it != r.data.end() && it->second == "hello";
    });
    CHECK(delivered);

    ::close(fds[1]);
    io.stop();
}

// Data written after removeSession() must not be attributed to that id.
void testRemovedSessionStopsDelivery() {
    IoThread io;
    std::string err;
    CHECK(io.start(&err));

    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));
    io.addSession(7, fds[0]);

    CHECK(::write(fds[1], "before", 6) == 6);
    Received got;
    CHECK(waitFor(io, got, [](const Received& r) {
        return r.data.count(7) != 0 && r.data.at(7) == "before";
    }));

    io.removeSession(7);
    CHECK(::write(fds[1], "after", 5) == 5);
    // Let the I/O thread notice anything even if it was already awake.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    pumpInto(io, got);
    auto it = got.data.find(7);
    CHECK(it != got.data.end());
    CHECK(it->second == "before");  // no "after" leaked through

    ::close(fds[0]);
    ::close(fds[1]);
    io.stop();
}

// Rapid add/remove churn around arriving data: ids must stay apart and no
// stale wake may deliver another session's bytes.
void testChurnKeepsIdsApart() {
    IoThread io;
    std::string err;
    CHECK(io.start(&err));

    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));

    io.addSession(10, fds[0]);
    CHECK(::write(fds[1], "ten", 3) == 3);
    Received got;
    CHECK(waitFor(io, got, [](const Received& r) {
        return r.data.count(10) != 0 && r.data.at(10) == "ten";
    }));

    io.removeSession(10);
    // Reuse the same main-owned fd under a new id; the old dup is gone.
    io.addSession(11, fds[0]);
    CHECK(::write(fds[1], "eleven", 6) == 6);
    CHECK(waitFor(io, got, [](const Received& r) {
        return r.data.count(11) != 0 && r.data.at(11) == "eleven";
    }));
    CHECK(got.data.count(10) != 0);
    CHECK(got.data[10] == "ten");

    io.removeSession(11);
    for (int i = 0; i < 20; ++i) {
        io.addSession(100 + i, fds[0]);
        io.removeSession(100 + i);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    // No crash, no data attributed to the churned ids.
    pumpInto(io, got);
    for (int i = 0; i < 20; ++i) CHECK(got.data.count(100 + i) == 0);

    ::close(fds[0]);
    ::close(fds[1]);
    io.stop();
}

// Final bytes written just before the peer closes must reach the app before
// the exit event (pump() delivers all data callbacks before all exits).
void testFinalDataBeforeExitIsDelivered() {
    IoThread io;
    std::string err;
    CHECK(io.start(&err));

    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));
    io.addSession(4, fds[0]);
    ::close(fds[0]);  // IoThread owns its duplicate

    CHECK(::write(fds[1], "final", 5) == 5);
    ::close(fds[1]);  // EOF + hangup after the data

    Received got;
    CHECK(waitFor(io, got, [](const Received& r) {
        return !r.exits.empty();
    }));
    CHECK(got.exits.size() == 1 && got.exits[0] == 4);
    CHECK(got.data.count(4) != 0);
    CHECK(got.data[4] == "final");

    io.stop();
}

// A chunk already queued for an id must be dropped when the main thread
// removes that session before pumping: the id may already belong to a new tab.
void testQueuedChunkDroppedAfterRemove() {
    IoThread io;
    std::string err;
    CHECK(io.start(&err));

    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));
    io.addSession(9, fds[0]);

    CHECK(::write(fds[1], "queued", 6) == 6);
    // Wait until the I/O thread has queued the chunk; pump() is the only
    // consumer, so it stays queued until this test asks for it.
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(2000);
    while (io.pendingChunks() == 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(io.pendingChunks() > 0);

    // Remove before letting the main loop pump; removeSession() marks the id
    // removed, so the already-queued chunk must not be delivered.
    io.removeSession(9);
    Received got;
    pumpInto(io, got);
    CHECK(got.data.count(9) == 0);
    CHECK(got.exits.empty());

    ::close(fds[0]);
    ::close(fds[1]);
    io.stop();
}

// On hangup all buffered output must be drained before the exit event is
// queued. >1 MiB is the interesting case: the ordinary per-wake cap must not
// truncate the tail once the peer is gone.
void testHangupDrainsLargeBacklog() {
    constexpr size_t kBacklogBytes = 2 * 1024 * 1024;

    int sv[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    // Let the writer queue the whole payload before the IoThread starts, so
    // the first poll reports POLLIN|POLLHUP with >1 MiB waiting.
    int bufSize = 4 * 1024 * 1024;
    CHECK(::setsockopt(sv[0], SOL_SOCKET, SO_RCVBUF, &bufSize,
                       sizeof(bufSize)) == 0);
    CHECK(::setsockopt(sv[1], SOL_SOCKET, SO_SNDBUF, &bufSize,
                       sizeof(bufSize)) == 0);
    // A buffer-sizing surprise must fail the test, not hang in the writer.
    struct timeval tv {};
    tv.tv_sec = 5;
    ::setsockopt(sv[1], SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    const pid_t child = ::fork();
    CHECK(child >= 0);
    if (child == 0) {
        ::close(sv[0]);
        std::vector<char> block(64 * 1024, 'x');
        size_t left = kBacklogBytes;
        while (left > 0) {
            const size_t n = std::min(left, block.size());
            const ssize_t w = ::write(sv[1], block.data(), n);
            if (w < 0) {
                if (errno == EINTR) continue;
                ::_exit(1);
            }
            left -= static_cast<size_t>(w);
        }
        ::close(sv[1]);
        ::_exit(0);
    }
    ::close(sv[1]);
    int status = 0;
    CHECK(::waitpid(child, &status, 0) == child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    IoThread io;
    std::string err;
    CHECK(io.start(&err));
    io.addSession(5, sv[0]);
    ::close(sv[0]);

    Received got;
    const bool done = waitFor(io, got, [](const Received& r) {
        return !r.exits.empty();
    }, 5000);
    CHECK(done);
    CHECK(got.data.count(5) != 0);
    // pump() runs every data callback before any exit callback, so observing
    // the exit proves the whole backlog arrived first.
    CHECK(got.data[5].size() == kBacklogBytes);

    io.stop();
}

}  // namespace

int main() {
    testDupOwnership();
    testRemovedSessionStopsDelivery();
    testChurnKeepsIdsApart();
    testFinalDataBeforeExitIsDelivered();
    testQueuedChunkDroppedAfterRemove();
    testHangupDrainsLargeBacklog();

    if (gFailures != 0) {
        std::fprintf(stderr, "%d io check(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("io: all checks passed\n");
    return EXIT_SUCCESS;
}
