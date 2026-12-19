// Platform memory helpers and the hidden/idle reclaim policy.
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/Memory.h"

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

void testReleaseCapacity() {
    std::vector<int> values(4096, 7);
    CHECK(values.capacity() >= 4096);
    releaseCapacity(values);
    CHECK(values.empty());
    CHECK(values.capacity() == 0);

    std::string text(8192, 'x');
    releaseCapacity(text);
    CHECK(text.empty());
    // libstdc++/libc++ keep small-string storage inline; the heap buffer is
    // gone either way.
    CHECK(text.capacity() < 64);

    std::deque<int> queue(256, 3);
    releaseCapacity(queue);
    CHECK(queue.empty());

    std::unordered_map<int, std::string> map;
    for (int i = 0; i < 512; ++i) map[i] = std::string(32, 'a');
    releaseCapacity(map);
    CHECK(map.empty());
    CHECK(map.find(1) == map.end());

    std::vector<int> kept(64, 5);
    kept.reserve(2048);
    shrinkCapacity(kept);
    CHECK(kept.size() == 64);
    CHECK(kept.front() == 5);
    CHECK(kept.back() == 5);
}

void testReleaseHeapPagesCallable() {
    // The call must be safe on every platform, including targets where it is
    // intentionally a no-op.
    releaseHeapPages();
    std::vector<char> scratch(256 * 1024, 0);
    scratch.front() = 1;
    releaseHeapPages();
    releaseHeapPages();
}

void testVisibleNeverReclaims() {
    IdleReclaimer reclaimer;
    reclaimer.setHidden(false, 100);
    CHECK(!reclaimer.hidden());
    reclaimer.noteActivity(200);
    CHECK(!reclaimer.pending());
    CHECK(!reclaimer.nextDeadlineMs().has_value());
    CHECK(!reclaimer.due(1000000));
    CHECK(!reclaimer.deepDue(1000000));
}

void testHideImmediateAndDeepRevisit() {
    IdleReclaimer reclaimer;
    reclaimer.setHidden(true, 1000);
    CHECK(reclaimer.hidden());
    CHECK(reclaimer.pending());
    CHECK(reclaimer.due(1000));
    CHECK(!reclaimer.deepDue(1000));
    CHECK(reclaimer.nextDeadlineMs() == uint64_t{1000});

    reclaimer.noteReclaimed(1000);
    CHECK(!reclaimer.due(1000));
    CHECK(!reclaimer.deepDue(1000));
    // The deep-idle revisit stays pending; hardware wake happens only then.
    CHECK(reclaimer.pending());
    CHECK(!reclaimer.due(1000 + IdleReclaimer::kDeepIdleDelayMs - 1));
    CHECK(reclaimer.due(1000 + IdleReclaimer::kDeepIdleDelayMs));
    CHECK(reclaimer.deepDue(1000 + IdleReclaimer::kDeepIdleDelayMs));
    CHECK(reclaimer.nextDeadlineMs() ==
          uint64_t{1000 + IdleReclaimer::kDeepIdleDelayMs});

    reclaimer.noteReclaimed(1000 + IdleReclaimer::kDeepIdleDelayMs);
    CHECK(!reclaimer.pending());
    CHECK(!reclaimer.nextDeadlineMs().has_value());
    CHECK(!reclaimer.due(100000));
}

void testActivityDebouncesAfterBurst() {
    IdleReclaimer reclaimer;
    reclaimer.setHidden(true, 0);
    CHECK(reclaimer.due(0));
    reclaimer.noteReclaimed(0);

    reclaimer.noteActivity(1000);
    CHECK(!reclaimer.due(1000 + IdleReclaimer::kActivityDelayMs - 1));
    CHECK(reclaimer.due(1000 + IdleReclaimer::kActivityDelayMs));
    CHECK(reclaimer.nextDeadlineMs() ==
          uint64_t{1000 + IdleReclaimer::kActivityDelayMs});

    // A later chunk pushes the deadline out instead of trimming mid-burst.
    reclaimer.noteActivity(1100);
    CHECK(!reclaimer.due(1000 + IdleReclaimer::kActivityDelayMs));
    CHECK(reclaimer.due(1100 + IdleReclaimer::kActivityDelayMs));
    reclaimer.noteReclaimed(1100 + IdleReclaimer::kActivityDelayMs);
    CHECK(!reclaimer.deepDue(1100 + IdleReclaimer::kActivityDelayMs));
    // The deep revisit still runs once at its own deadline.
    const uint64_t deepAt = IdleReclaimer::kDeepIdleDelayMs;
    CHECK(!reclaimer.deepDue(deepAt - 1));
    CHECK(reclaimer.deepDue(deepAt));
    reclaimer.noteReclaimed(deepAt);
    CHECK(!reclaimer.pending());
}

void testDeepReclaimPreservesPendingActivity() {
    IdleReclaimer reclaimer;
    reclaimer.setHidden(true, 0);
    reclaimer.noteReclaimed(0);
    // Activity arrives shortly before the deep revisit. The deep reclaim
    // runs first, but it must not swallow the debounced activity deadline.
    reclaimer.noteActivity(1900);
    CHECK(!reclaimer.due(1999));
    CHECK(reclaimer.due(2000));
    CHECK(reclaimer.deepDue(2000));
    reclaimer.noteReclaimed(2000);
    CHECK(!reclaimer.deepDue(2100));
    CHECK(reclaimer.pending());
    // Everything is in one burst, so the next revisit waits for the throttle.
    const uint64_t next =
        std::max<uint64_t>(1900 + IdleReclaimer::kActivityDelayMs,
                           2000 + IdleReclaimer::kMinIntervalMs);
    CHECK(!reclaimer.due(next - 1));
    CHECK(reclaimer.due(next));
    reclaimer.noteReclaimed(next);
    CHECK(!reclaimer.pending());
}

void testQuickShowHideIsThrottled() {
    IdleReclaimer reclaimer;
    reclaimer.setHidden(true, 100);
    reclaimer.noteReclaimed(100);
    reclaimer.setHidden(false, 200);
    reclaimer.setHidden(true, 300);
    // Re-hiding inside the minimum interval postpones the trim instead of
    // running it twice in quick succession.
    const uint64_t next = 100 + IdleReclaimer::kMinIntervalMs;
    CHECK(!reclaimer.due(next - 1));
    CHECK(reclaimer.due(next));
    CHECK(reclaimer.nextDeadlineMs() == next);
    reclaimer.noteReclaimed(next);
    CHECK(reclaimer.deepDue(300 + IdleReclaimer::kDeepIdleDelayMs));
}

void testShowCancelsPending() {
    IdleReclaimer reclaimer;
    reclaimer.setHidden(true, 0);
    CHECK(reclaimer.due(0));
    reclaimer.setHidden(false, 10);
    CHECK(!reclaimer.due(0));
    CHECK(!reclaimer.due(100000));
    CHECK(!reclaimer.deepDue(100000));
    CHECK(!reclaimer.nextDeadlineMs().has_value());
    reclaimer.noteActivity(20);
    CHECK(!reclaimer.pending());
}

void testContinuousActivityDoesNotThrash() {
    IdleReclaimer reclaimer;
    reclaimer.setHidden(true, 0);
    CHECK(reclaimer.due(0));
    reclaimer.noteReclaimed(0);
    int reclaims = 0;
    // A chunk every 50 ms: the activity debounce keeps moving ahead of now, so
    // only the single deep-idle revisit at 2 s may run during the burst.
    for (uint64_t t = 0; t <= 10000; t += 50) {
        if (t != 0) reclaimer.noteActivity(t);
        if (reclaimer.due(t)) {
            ++reclaims;
            reclaimer.noteReclaimed(t);
        }
    }
    CHECK(reclaims <= 1);
    // Once output stops, the activity deadline still fires exactly once.
    const uint64_t afterStop =
        10000 + IdleReclaimer::kActivityDelayMs;
    CHECK(!reclaimer.due(afterStop - 1));
    CHECK(reclaimer.due(afterStop));
    reclaimer.noteReclaimed(afterStop);
    CHECK(!reclaimer.pending());
}

}  // namespace

int main() {
    testReleaseCapacity();
    testReleaseHeapPagesCallable();
    testVisibleNeverReclaims();
    testHideImmediateAndDeepRevisit();
    testActivityDebouncesAfterBurst();
    testDeepReclaimPreservesPendingActivity();
    testQuickShowHideIsThrottled();
    testShowCancelsPending();
    testContinuousActivityDoesNotThrash();

    if (gFailures != 0) {
        std::fprintf(stderr, "%d memory check(s) failed\n", gFailures);
        return 1;
    }
    std::printf("memory: all checks passed\n");
    return 0;
}
