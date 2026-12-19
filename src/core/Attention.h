// Timing for the transient in-app attention reminder (visual bell and
// notification/audio fallback). Header-only and pure so tests can pin the
// curve; Renderer owns the drawing and App owns the start time.
#pragma once

#include <cmath>
#include <cstdint>

namespace pt {

// How long one alert keeps the border visible. Long enough to be noticed
// without becoming permanent chrome; a new alert restarts the window.
inline constexpr uint64_t kAttentionDurationMs = 1800;

// Overlay strength 0..1 for `elapsedMs` since the alert was raised. Starts
// fully visible so the first frame cannot be missed, pulses twice, and fades
// to zero at kAttentionDurationMs. Expired ages return 0.
inline float attentionPulse(uint64_t elapsedMs) {
    if (elapsedMs >= kAttentionDurationMs) return 0.0f;
    constexpr float kPi = 3.14159265358979323846f;
    const float t = static_cast<float>(elapsedMs) /
                    static_cast<float>(kAttentionDurationMs);
    const float pulse = 0.65f + 0.35f * std::cos(t * 4.0f * kPi);
    const float value = (1.0f - t) * pulse;
    return value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
}

}  // namespace pt
