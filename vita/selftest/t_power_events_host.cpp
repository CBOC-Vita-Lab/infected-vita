// Host test of the power notification rules (platform/power_events.h):
//   g++ -O2 -std=c++17 -Wall -Wextra -Ivita/platform vita/selftest/t_power_events_host.cpp -o /tmp/t_power && /tmp/t_power
#include "../platform/power_events.h"

#include <stdio.h>

using namespace plat;

static int bad = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad++; } } while (0)

int main() {
    const PowerBitSets s{0x10u, 0x20u, 0x40u};
    const uint64_t reg = 62000;
    PowerEvent e = power_event(s, 0x40u, 162000, reg, false);   // the notification that registering makes
    CHECK(!e.suspend && !e.resume);
    e = power_event(s, 0x10u, 162000, reg, false);
    CHECK(!e.suspend && !e.resume);
    e = power_event(s, 0x20u, 162000, reg, false);              // an explicit resume always counts
    CHECK(e.resume);
    e = power_event(s, 0x10u, 60000000, reg, false);            // an ordinary sleep is recorded
    CHECK(e.suspend && !e.resume);
    e = power_event(s, 0x40u, 61000000, reg, true);             // only AFTER_SYSTEM_RESUME, after a suspend
    CHECK(!e.suspend && e.resume);
    e = power_event(s, 0x40u, 61000000, reg, false);
    CHECK(!e.resume);
    e = power_event(s, 0x30u, 61000000, reg, false);            // suspend and resume merged: a resume
    CHECK(!e.suspend && e.resume);
    e = power_event(s, 0x50u, 61000000, reg, false);            // suspend and AFTER_SYSTEM_RESUME merged: both
    CHECK(e.suspend && e.resume);
    e = power_event(s, 0x100u, 61000000, reg, true);            // battery and the like
    CHECK(!e.suspend && !e.resume);
    printf(bad ? "t_power_events_host: %d FAILED\n" : "t_power_events_host: OK\n", bad);
    return bad ? 1 : 0;
}
