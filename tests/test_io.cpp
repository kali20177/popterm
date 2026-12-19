// IoThread ownership and removal semantics: the thread dups every fd, and a
// removed session must never receive data that arrives afterwards. Sessions are
// keyed by their Channel handle, so a re-used numeric id cannot alias the old
// registration.
#include <poll.h>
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
#include <utility>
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
    // Keyed by channel identity, not by numeric id: the same id may be
    // registered twice and the two registrations must stay distinguishable.
    std::map<const IoThread::Channel*, std::string> data;
    std::vector<const IoThread::Channel*> exits;
};

void pumpInto(IoThread& io, Received& out) {
    io.pump(
        [&out](const IoThread::ChannelPtr& channel, std::string_view chunk) {
            out.data[channel.get()] += chunk;
        },
        [&out](const IoThread::ChannelPtr& channel, int) {
            out.exits.push_back(channel.get());
        });
}

IoThread::ChannelPtr addChannel(IoThread& io, int id, int fd) {
    auto added = io.addSession(id, fd);
    if (!added) return nullptr;
    return std::move(*added);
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
    CHECK(io.start());

    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));
    const IoThread::ChannelPtr channel = addChannel(io, 1, fds[0]);
    CHECK(channel != nullptr);
    if (!channel) {
        ::close(fds[0]);
        ::close(fds[1]);
        io.stop();
        return;
    }
    CHECK(channel->id() == 1);
    CHECK(channel->live());
    ::close(fds[0]);  // IoThread keeps its own duplicate

    CHECK(::write(fds[1], "hello", 5) == 5);
    Received got;
    const bool delivered = waitFor(io, got, [&](const Received& r) {
        auto it = r.data.find(channel.get());
        return it != r.data.end() && it->second == "hello";
    });
    CHECK(delivered);

    ::close(fds[1]);
    io.stop();
}

// Data written after removeSession() must not be attributed to that channel.
void testRemovedSessionStopsDelivery() {
    IoThread io;
    CHECK(io.start());

    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));
    const IoThread::ChannelPtr channel = addChannel(io, 7, fds[0]);
    CHECK(channel != nullptr);

    CHECK(::write(fds[1], "before", 6) == 6);
    Received got;
    CHECK(waitFor(io, got, [&](const Received& r) {
        auto it = r.data.find(channel.get());
        return it != r.data.end() && it->second == "before";
    }));

    io.removeSession(channel);
    CHECK(!channel->live());
    CHECK(::write(fds[1], "after", 5) == 5);
    // Let the I/O thread notice anything even if it was already awake.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    pumpInto(io, got);
    auto it = got.data.find(channel.get());
    CHECK(it != got.data.end());
    CHECK(it->second == "before");  // no "after" leaked through

    ::close(fds[0]);
    ::close(fds[1]);
    io.stop();
}

// Rapid add/remove churn around arriving data: channels must stay apart and no
// stale wake may deliver another session's bytes.
void testChurnKeepsIdsApart() {
    IoThread io;
    CHECK(io.start());

    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));

    const IoThread::ChannelPtr ten = addChannel(io, 10, fds[0]);
    CHECK(ten != nullptr);
    CHECK(::write(fds[1], "ten", 3) == 3);
    Received got;
    CHECK(waitFor(io, got, [&](const Received& r) {
        auto it = r.data.find(ten.get());
        return it != r.data.end() && it->second == "ten";
    }));

    io.removeSession(ten);
    // Reuse the same main-owned fd under a new id; the old dup is gone.
    const IoThread::ChannelPtr eleven = addChannel(io, 11, fds[0]);
    CHECK(eleven != nullptr);
    CHECK(::write(fds[1], "eleven", 6) == 6);
    CHECK(waitFor(io, got, [&](const Received& r) {
        auto it = r.data.find(eleven.get());
        return it != r.data.end() && it->second == "eleven";
    }));
    CHECK(got.data.count(ten.get()) != 0);
    CHECK(got.data[ten.get()] == "ten");

    io.removeSession(eleven);
    std::vector<IoThread::ChannelPtr> churned;
    churned.reserve(20);
    for (int i = 0; i < 20; ++i) {
        const IoThread::ChannelPtr channel = addChannel(io, 100 + i, fds[0]);
        CHECK(channel != nullptr);
        if (!channel) break;
        churned.push_back(channel);
        io.removeSession(channel);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    // No crash, no data attributed to the churned channels.
    pumpInto(io, got);
    for (const IoThread::ChannelPtr& channel : churned) {
        CHECK(got.data.count(channel.get()) == 0);
    }

    ::close(fds[0]);
    ::close(fds[1]);
    io.stop();
}

// Final bytes written just before the peer closes must reach the app before
// the exit event (pump() delivers all data callbacks before all exits).
void testFinalDataBeforeExitIsDelivered() {
    IoThread io;
    CHECK(io.start());

    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));
    const IoThread::ChannelPtr channel = addChannel(io, 4, fds[0]);
    CHECK(channel != nullptr);
    ::close(fds[0]);  // IoThread owns its duplicate

    CHECK(::write(fds[1], "final", 5) == 5);
    ::close(fds[1]);  // EOF + hangup after the data

    Received got;
    CHECK(waitFor(io, got, [](const Received& r) {
        return !r.exits.empty();
    }));
    CHECK(got.exits.size() == 1 && got.exits[0] == channel.get());
    CHECK(got.data.count(channel.get()) != 0);
    CHECK(got.data[channel.get()] == "final");

    // The exit event is reported exactly once.
    Received again;
    pumpInto(io, again);
    CHECK(again.exits.empty());

    io.stop();
}

// A chunk already queued for a channel must be dropped when the main thread
// removes that session before pumping.
void testQueuedChunkDroppedAfterRemove() {
    IoThread io;
    CHECK(io.start());

    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));
    const IoThread::ChannelPtr channel = addChannel(io, 9, fds[0]);
    CHECK(channel != nullptr);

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

    // Remove before letting the main loop pump; the channel is marked dead, so
    // the already-queued chunk must not be delivered.
    io.removeSession(channel);
    // Give a wake that was already past its liveness check time to enqueue.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    Received got;
    pumpInto(io, got);
    CHECK(got.data.count(channel.get()) == 0);
    CHECK(got.exits.empty());

    ::close(fds[0]);
    ::close(fds[1]);
    io.stop();
}

// Re-adding the same numeric id must create a distinct channel: data queued
// for the old registration cannot be delivered to the new one.
void testIdReuseCreatesDistinctChannel() {
    IoThread io;
    CHECK(io.start());

    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));
    const IoThread::ChannelPtr first = addChannel(io, 21, fds[0]);
    CHECK(first != nullptr);

    CHECK(::write(fds[1], "old", 3) == 3);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(2000);
    while (io.pendingChunks() == 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(io.pendingChunks() > 0);

    // Same id, new registration: addSession() replaces the old session and
    // gives the caller a fresh channel identity.
    const IoThread::ChannelPtr second = addChannel(io, 21, fds[0]);
    CHECK(second != nullptr);
    CHECK(second.get() != first.get());
    CHECK(!first->live());
    CHECK(second->live());
    CHECK(second->id() == 21);

    Received got;
    pumpInto(io, got);
    CHECK(got.data.count(first.get()) == 0);   // stale chunk dropped
    CHECK(got.data.count(second.get()) == 0);  // and not handed to the new one

    CHECK(::write(fds[1], "new", 3) == 3);
    CHECK(waitFor(io, got, [&](const Received& r) {
        auto it = r.data.find(second.get());
        return it != r.data.end() && it->second == "new";
    }));
    CHECK(got.data.count(first.get()) == 0);

    io.removeSession(second);
    ::close(fds[0]);
    ::close(fds[1]);
    io.stop();
}

// An exit event queued (or about to be queued) for a channel that the main
// thread removed must be dropped, exactly like stale data.
void testExitForRemovedChannelIsDropped() {
    IoThread io;
    CHECK(io.start());

    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));
    const IoThread::ChannelPtr channel = addChannel(io, 31, fds[0]);
    CHECK(channel != nullptr);

    CHECK(::write(fds[1], "bye", 3) == 3);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(2000);
    while (io.pendingChunks() == 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(io.pendingChunks() > 0);
    ::close(fds[1]);  // EOF: the I/O thread queues an exit for this channel
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    io.removeSession(channel);
    CHECK(!channel->live());
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    Received got;
    pumpInto(io, got);
    CHECK(got.data.count(channel.get()) == 0);
    CHECK(got.exits.empty());

    ::close(fds[0]);
    io.stop();
}

// On hangup all buffered output must be drained before the exit event is
// queued. >1 MiB is the interesting case: the ordinary per-wake cap must not
// truncate the tail once the peer is gone.
void testHangupDrainsLargeBacklog() {
    int sv[2] = {-1, -1};
    CHECK(::socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    // Let the writer queue the whole payload before the IoThread starts, so
    // the first poll reports POLLIN|POLLHUP with the backlog waiting.
    int bufSize = 4 * 1024 * 1024;
    CHECK(::setsockopt(sv[0], SOL_SOCKET, SO_RCVBUF, &bufSize,
                       sizeof(bufSize)) == 0);
    CHECK(::setsockopt(sv[1], SOL_SOCKET, SO_SNDBUF, &bufSize,
                       sizeof(bufSize)) == 0);
    // Linux clamps both buffers to net.core.rmem_max/wmem_max (212992 bytes by
    // default), so the kernel would never accept the 4 MiB request there and a
    // fixed 2 MiB payload would deadlock the writer. Size the backlog from what
    // the kernel actually granted; the buffer grants report twice the usable
    // space, hence the halving.
    auto granted = [](int fd, int option) {
        int value = 0;
        socklen_t length = sizeof(value);
        return ::getsockopt(fd, SOL_SOCKET, option, &value, &length) == 0
                   ? static_cast<size_t>(value)
                   : 0u;
    };
    const size_t sendBuffer = granted(sv[1], SO_SNDBUF);
    const size_t recvBuffer = granted(sv[0], SO_RCVBUF);
    // Three quarters of the smaller buffer leaves headroom for socket overhead,
    // so the writer queues everything without blocking.
    const size_t usable = std::min(sendBuffer, recvBuffer) / 2 * 3 / 4;
    const size_t kBacklogBytes =
        std::max<size_t>(64 * 1024, std::min<size_t>(2 * 1024 * 1024, usable));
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
    CHECK(io.start());
    const IoThread::ChannelPtr channel = addChannel(io, 5, sv[0]);
    CHECK(channel != nullptr);
    ::close(sv[0]);

    Received got;
    const bool done = waitFor(io, got, [](const Received& r) {
        return !r.exits.empty();
    }, 5000);
    CHECK(done);
    CHECK(got.data.count(channel.get()) != 0);
    // pump() runs every data callback before any exit callback, so observing
    // the exit proves the whole backlog arrived first.
    CHECK(got.data[channel.get()].size() == kBacklogBytes);

    io.stop();
}


// The I/O thread's own poll loop wakes itself via a private pipe; data and
// exits for the main loop must use a separate notification descriptor that the
// I/O thread never drains. Otherwise the main loop's event waiter can miss a
// wake when the I/O thread drains the shared pipe first.
void testMainWakeIsNotDrainedByIoLoop() {
    IoThread io;
    CHECK(io.start());
    CHECK(io.wakeFd() >= 0);

    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));
    const IoThread::ChannelPtr channel = addChannel(io, 41, fds[0]);
    CHECK(channel != nullptr);
    CHECK(::write(fds[1], "wake", 4) == 4);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(2000);
    while (io.pendingChunks() == 0 &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK(io.pendingChunks() > 0);
    // Give the I/O loop several turns to poll and (incorrectly) drain a shared
    // wake pipe before we check the main-loop notification descriptor.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    pollfd pfd{io.wakeFd(), POLLIN, 0};
    CHECK(::poll(&pfd, 1, 0) == 1);
    CHECK((pfd.revents & POLLIN) != 0);
    io.drainWake();
    pfd.revents = 0;
    CHECK(::poll(&pfd, 1, 0) == 0);

    ::close(fds[0]);
    ::close(fds[1]);
    io.stop();
}

}  // namespace

int main() {
    testDupOwnership();
    testRemovedSessionStopsDelivery();
    testChurnKeepsIdsApart();
    testFinalDataBeforeExitIsDelivered();
    testQueuedChunkDroppedAfterRemove();
    testIdReuseCreatesDistinctChannel();
    testExitForRemovedChannelIsDropped();
    testHangupDrainsLargeBacklog();
    testMainWakeIsNotDrainedByIoLoop();

    if (gFailures != 0) {
        std::fprintf(stderr, "%d io check(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("io: all checks passed\n");
    return EXIT_SUCCESS;
}
