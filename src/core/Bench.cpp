#include "core/Bench.h"

#include <chrono>
#include <cstdlib>

namespace pt {
namespace {

int64_t gProcessStartNs = 0;

int64_t nowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

}  // namespace

void benchMarkProcessStart() {
    if (gProcessStartNs != 0) return;
    if (std::getenv("POPTERM_BENCH") == nullptr) return;
    gProcessStartNs = nowNs();
}

int64_t benchProcessStartNs() { return gProcessStartNs; }

}  // namespace pt
