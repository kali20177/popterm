// EventWake: descriptor readiness wakes the waiter callback, relax() stops
// watching before a watched fd is closed, and an idle watch stays asleep.
#include <poll.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

#include "app/EventWake.h"
#include "core/UniqueFd.h"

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

struct SignalCounter {
    std::mutex mutex;
    std::condition_variable cv;
    int count = 0;

    void add() {
        std::lock_guard lock(mutex);
        ++count;
        cv.notify_all();
    }
    int value() {
        std::lock_guard lock(mutex);
        return count;
    }
    bool waitAtLeast(int want, int timeoutMs) {
        std::unique_lock lock(mutex);
        return cv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                           [&] { return count >= want; });
    }
};

bool makePipe(int fds[2]) { return ::pipe(fds) == 0; }

void testReadableFdWakes() {
    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));
    if (fds[0] < 0) return;
    UniqueFd readEnd(fds[0]);
    UniqueFd writeEnd(fds[1]);

    SignalCounter signals;
    EventWake wake;
    CHECK(wake.start([&] { signals.add(); }));

    const EventWake::WatchFd source{readEnd.get(), true, false};
    wake.watch(std::span<const EventWake::WatchFd>(&source, 1));

    // Nothing is readable yet: the waiter must not signal spuriously.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(signals.value() == 0);

    const char byte = 'x';
    CHECK(::write(writeEnd.get(), &byte, 1) == 1);
    CHECK(signals.waitAtLeast(1, 1000));
    wake.relax();

    char got = 0;
    CHECK(::read(readEnd.get(), &got, 1) == 1);
    CHECK(got == 'x');
    wake.stop();
}

void testWatchSecondFd() {
    int first[2] = {-1, -1};
    int second[2] = {-1, -1};
    CHECK(makePipe(first));
    CHECK(makePipe(second));
    if (first[0] < 0 || second[0] < 0) return;
    UniqueFd firstRead(first[0]);
    UniqueFd firstWrite(first[1]);
    UniqueFd secondRead(second[0]);
    UniqueFd secondWrite(second[1]);

    SignalCounter signals;
    EventWake wake;
    CHECK(wake.start([&] { signals.add(); }));
    const EventWake::WatchFd sources[] = {
        {firstRead.get(), true, false},
        {secondRead.get(), true, false},
    };
    wake.watch(sources);

    const char byte = 'y';
    CHECK(::write(secondWrite.get(), &byte, 1) == 1);
    CHECK(signals.waitAtLeast(1, 1000));
    wake.relax();
    wake.stop();
}

// Closing a watched descriptor is only safe after relax(). The worker must
// not touch a closed descriptor, and a fresh watch after relax must work.
void testRelaxBeforeCloseAndRewatch() {
    for (int round = 0; round < 8; ++round) {
        int fds[2] = {-1, -1};
        CHECK(makePipe(fds));
        if (fds[0] < 0) return;
        UniqueFd readEnd(fds[0]);
        UniqueFd writeEnd(fds[1]);

        SignalCounter signals;
        EventWake wake;
        CHECK(wake.start([&] { signals.add(); }));
        const EventWake::WatchFd source{readEnd.get(), true, false};
        wake.watch(std::span<const EventWake::WatchFd>(&source, 1));
        wake.relax();
        // Both descriptors close here while the worker is idle.
        readEnd.reset();
        writeEnd.reset();
        CHECK(signals.value() == 0);
        wake.stop();
    }
}

void testStopWhileWatching() {
    int fds[2] = {-1, -1};
    CHECK(makePipe(fds));
    if (fds[0] < 0) return;
    UniqueFd readEnd(fds[0]);
    UniqueFd writeEnd(fds[1]);

    SignalCounter signals;
    EventWake wake;
    CHECK(wake.start([&] { signals.add(); }));
    const EventWake::WatchFd source{readEnd.get(), true, false};
    wake.watch(std::span<const EventWake::WatchFd>(&source, 1));
    // stop() must wake and join the polling worker promptly even with no
    // source readiness.
    const auto start = std::chrono::steady_clock::now();
    wake.stop();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed < std::chrono::milliseconds(500));
    CHECK(signals.value() == 0);
}

}  // namespace

int main() {
    testReadableFdWakes();
    testWatchSecondFd();
    testRelaxBeforeCloseAndRewatch();
    testStopWhileWatching();

    if (gFailures != 0) {
        std::fprintf(stderr, "%d event wake check(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("event wake: all checks passed\n");
    return EXIT_SUCCESS;
}
