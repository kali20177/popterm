// Memory-return helpers and the hidden/idle reclaim schedule.
//
// The heap trim is deliberately behind one platform helper: Linux/glibc uses
// malloc_trim, macOS asks malloc for pressure relief, and every other target
// keeps a safe no-op. The call affects only the calling process's heap, never
// PTY children or helper processes, and callers restrict it to hidden/idle
// turns so the show/first-frame path pays nothing.
#pragma once

#include <cstdint>
#include <optional>
#include <utility>

namespace pt {

// Returns free heap pages owned by this process to the OS. Safe to call
// repeatedly; a no-op where the platform has no supported call.
void releaseHeapPages();

// Empties `container` and drops its allocated capacity. Standard sequence,
// string and associative containers support swap with a value-initialized one.
template <class Container>
void releaseCapacity(Container& container) {
    Container empty;
    container.swap(empty);
}

// Drops spare capacity while preserving live elements. The standard library
// may choose not to shrink; this is a best-effort trim for non-empty state.
template <class Container>
void shrinkCapacity(Container& container) {
    container.shrink_to_fit();
}

// Hidden/idle memory-reclaim schedule, independent of SDL.
//
// App feeds it the clock and hidden visibility. It coalesces bursts of hidden
// activity (PTY output, cleared scrollback, closed search/settings) and
// throttles actual reclaims so repeated output cannot call releaseHeapPages()
// on every loop turn.
//
//  - Entering hidden requests one reclaim immediately (after the throttle) and
//    schedules one deep-idle revisit kDeepIdleDelayMs later for allocations
//    that were still settling when the hide finished.
//  - Hidden activity requests a reclaim kActivityDelayMs after the activity
//    stops, so heavy hidden output is trimmed once it goes quiet.
//  - Becoming visible cancels every pending deadline; nothing due while shown
//    can leak into a wake or first-frame path.
class IdleReclaimer {
public:
    static constexpr uint64_t kActivityDelayMs = 250;
    static constexpr uint64_t kMinIntervalMs = 500;
    static constexpr uint64_t kDeepIdleDelayMs = 2000;

    void setHidden(bool hidden, uint64_t nowMs);
    // A hidden-path event that may have freed or allocated memory. No-op while
    // visible, so callers can report output without branching themselves.
    void noteActivity(uint64_t nowMs);
    // True when the caller should reclaim now. Does not mutate state.
    bool due(uint64_t nowMs) const;
    // True when the deep-idle revisit specifically is due (the same call is
    // also reported by due()). Lets callers release wake-sensitive caches
    // only after the window stayed hidden, not on every hide/show cycle.
    bool deepDue(uint64_t nowMs) const;
    // Records a reclaim that ran at nowMs (after due() returned true).
    void noteReclaimed(uint64_t nowMs);
    // Earliest time due() can turn true, or nullopt when nothing is pending.
    std::optional<uint64_t> nextDeadlineMs() const;

    bool hidden() const { return hidden_; }
    bool pending() const { return pending_ || deepPending_; }

private:
    uint64_t throttled(uint64_t requested) const;

    bool hidden_ = false;
    bool pending_ = false;
    bool deepPending_ = false;
    bool reclaimed_ = false;
    uint64_t dueMs_ = 0;
    uint64_t deepDueMs_ = 0;
    uint64_t lastReclaimMs_ = 0;
};

}  // namespace pt
