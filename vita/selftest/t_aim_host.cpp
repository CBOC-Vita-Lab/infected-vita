// Host test of the twin-stick aim arithmetic (port/host/infected_aim.hpp):
//   g++ -O2 -std=c++17 -Wall -Wextra vita/selftest/t_aim_host.cpp -o /tmp/t_aim_host && /tmp/t_aim_host
#include "../../port/host/infected_aim.hpp"

#include <cmath>
#include <stdio.h>

using namespace infected::aim;

static int bad = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad++; } } while (0)

// `seconds` of ticks at `fps`; returns the bias.
static float run(float bias, float ry, bool moving, float seconds, float fps, float rx = 0.0f) {
    float idle = 0.0f;
    for (int i = 0; i < static_cast<int>(seconds * fps + 0.5f); ++i)
        bias = pitch_step(bias, idle, rx, ry, moving, false, 190.0f, -22.0f, 22.0f, 1.0f / fps);
    return bias;
}

int main() {
    CHECK(aim_curve(0.0f) == 0.0f);
    CHECK(std::fabs(aim_curve(1.0f) - 1.0f) < 1e-6f);
    CHECK(std::fabs(aim_curve(-0.2f) + 0.096f) < 1e-6f);      // 0.35 v + 0.65 v^2

    for (float fps : {30.0f, 60.0f}) {
        CHECK(run(15.0f, 0.20f, true, 3.0f, fps) == 15.0f);   // held inside the dead band: keep
        CHECK(run(15.0f, -0.34f, true, 3.0f, fps, 1.0f) == 15.0f);   // held while turning at full x: keep
        CHECK(run(15.0f, 0.0f, false, 3.0f, fps) == 15.0f);   // released, standing: the look stays
        CHECK(run(15.0f, 0.0f, true, 0.5f, fps) == 15.0f);    // walking: not before 0.6 s
        CHECK(run(15.0f, 0.0f, true, 3.0f, fps) == 0.0f);     // walking: back to level
        CHECK(run(0.0f, 1.0f, false, 2.0f, fps) == 22.0f);    // the stick pitches, clamped
    }

    // The same damping per second at any frame rate.
    for (bool turning : {false, true}) {
        const float a = std::pow(yaw_lag_keep(turning, 1.0f / 30.0f), 3.0f);
        const float b = std::pow(yaw_lag_keep(turning, 1.0f / 60.0f), 6.0f);
        CHECK(std::fabs(a - b) < 1e-6f);
    }
    CHECK(std::fabs(yaw_lag_keep(true, 1.0f / 60.0f) - 0.25f) < 1e-6f);

    printf(bad ? "t_aim_host: %d FAILED\n" : "t_aim_host: OK\n", bad);
    return bad ? 1 : 0;
}
