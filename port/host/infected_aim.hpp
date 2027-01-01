// infected_aim.hpp - the arithmetic of the twin-stick aim (infected_controls.cpp). Header only and free of guest and platform
// code, so the host test (vita/selftest/t_aim_host.cpp) runs the exact same code.
#pragma once

#include <algorithm>
#include <cmath>

namespace infected::aim {

constexpr float kPitchSensScale = 0.55f;
constexpr float kRecentreDelayS = 0.60f;
constexpr float kRecentreDegPerSec = 18.0f;
constexpr float kStickHeld = 0.05f;   // right stick y above this is being held on purpose (it is past the deadzone already)
constexpr float kMoving = 0.01f;      // left stick magnitude that moves the player

// Stick deflection (-1..1) to turn rate (-1..1): gentle near the centre, full at the rim.
inline float aim_curve(float v) noexcept {
    const float av = std::fabs(v);
    return (v >= 0.0f ? 1.0f : -1.0f) * (0.35f * av + 0.65f * v * v);
}

// The part of the camera's yaw lag kept after a tick of dt seconds: 0.25 (turning) or 0.60 (not) per 1/60 s, at any frame rate.
inline float yaw_lag_keep(bool turning, float dt) noexcept {
    return std::pow(turning ? 0.25f : 0.60f, dt * 60.0f);
}

// One camera tick of the pitch bias (degrees). The right stick moves it; holding the stick keeps it; with the stick released it
// returns to level only while the player walks, so a deliberate look up or down stays when standing.
inline float pitch_step(float bias, float &idle_s, float rx, float ry, bool moving, bool invert, float sens_deg_s,
                        float min_bias, float max_bias, float dt) noexcept {
    const float y_thresh = std::max(0.22f, 0.35f * std::fabs(rx));   // turning must not drag the pitch along
    const float abs_ry = std::fabs(ry);
    if (abs_ry > y_thresh) {
        idle_s = 0.0f;
        float in = (ry >= 0.0f ? 1.0f : -1.0f) * (abs_ry - y_thresh) / (1.0f - y_thresh);
        if (invert) in = -in;
        const float c = aim_curve(in);
        if (dt > 0.0f && std::fabs(c) > 0.001f) return std::clamp(bias + c * kPitchSensScale * sens_deg_s * dt, min_bias, max_bias);
    } else if (abs_ry > kStickHeld || !moving) {
        idle_s = 0.0f;
    } else if (dt > 0.0f) {
        idle_s = std::min(1.0f, idle_s + dt);
        if (idle_s >= kRecentreDelayS && bias != 0.0f) {
            const float step = kRecentreDegPerSec * dt;
            if (std::fabs(bias) <= step) return 0.0f;
            return bias + (bias > 0.0f ? -step : step);
        }
    }
    return bias;
}

} // namespace infected::aim
