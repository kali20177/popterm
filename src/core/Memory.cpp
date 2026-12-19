#include "core/Memory.h"

#include <algorithm>
#include <cstdlib>

#if defined(__GLIBC__)
#include <malloc.h>
#elif defined(__APPLE__)
#include <malloc/malloc.h>
#endif

namespace pt {

void releaseHeapPages() {
#if defined(__GLIBC__)
    (void)::malloc_trim(0);
#elif defined(__APPLE__)
    (void)malloc_zone_pressure_relief(nullptr, 0);
#endif
}

void IdleReclaimer::setHidden(bool hidden, uint64_t nowMs) {
    if (hidden == hidden_) return;
    hidden_ = hidden;
    if (!hidden) {
        pending_ = false;
        deepPending_ = false;
        dueMs_ = 0;
        deepDueMs_ = 0;
        return;
    }
    // Just hid: reclaim once on the next hidden turn and revisit once after
    // the deep-idle delay. The throttle can postpone the immediate request.
    pending_ = true;
    dueMs_ = nowMs;
    deepPending_ = true;
    deepDueMs_ = nowMs + kDeepIdleDelayMs;
}

void IdleReclaimer::noteActivity(uint64_t nowMs) {
    if (!hidden_) return;
    pending_ = true;
    dueMs_ = nowMs + kActivityDelayMs;
}

bool IdleReclaimer::due(uint64_t nowMs) const {
    if (!hidden_) return false;
    if (pending_ && nowMs >= throttled(dueMs_)) return true;
    if (deepDue(nowMs)) return true;
    return false;
}

bool IdleReclaimer::deepDue(uint64_t nowMs) const {
    return hidden_ && deepPending_ && nowMs >= throttled(deepDueMs_);
}

void IdleReclaimer::noteReclaimed(uint64_t nowMs) {
    if (pending_ && nowMs >= throttled(dueMs_)) {
        pending_ = false;
        dueMs_ = 0;
    }
    if (deepPending_ && nowMs >= throttled(deepDueMs_)) {
        deepPending_ = false;
        deepDueMs_ = 0;
    }
    reclaimed_ = true;
    lastReclaimMs_ = nowMs;
}

std::optional<uint64_t> IdleReclaimer::nextDeadlineMs() const {
    if (!hidden_) return std::nullopt;
    bool have = false;
    uint64_t earliest = 0;
    const auto consider = [&](uint64_t requested) {
        const uint64_t at = throttled(requested);
        if (!have || at < earliest) {
            earliest = at;
            have = true;
        }
    };
    if (pending_) consider(dueMs_);
    if (deepPending_) consider(deepDueMs_);
    if (!have) return std::nullopt;
    return earliest;
}

uint64_t IdleReclaimer::throttled(uint64_t requested) const {
    if (!reclaimed_) return requested;
    return std::max(requested, lastReclaimMs_ + kMinIntervalMs);
}

}  // namespace pt
