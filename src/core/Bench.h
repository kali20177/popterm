// Process-start timestamp for the cold-start benchmark. main() calls
// benchMarkProcessStart() as its first statement, so the dynamic loader has
// already run and is excluded; the timestamp covers argument parsing, app
// startup and the path to the first frame.
#pragma once

#include <cstdint>

namespace pt {

// Captures the monotonic timestamp when POPTERM_BENCH is set. Idempotent and
// a no-op when the variable is absent, so a normal launch pays one getenv.
void benchMarkProcessStart();

// Timestamp recorded by benchMarkProcessStart(), or 0 when benchmarking is
// off. Nanoseconds from an arbitrary steady-clock epoch; only differences are
// meaningful.
int64_t benchProcessStartNs();

}  // namespace pt
