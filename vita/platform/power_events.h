// power_events.h - what one power callback notification means (platform_vita.cpp). No platform calls: host test
// selftest/t_power_events_host.cpp.
#pragma once

#include <stdint.h>

namespace plat {

struct PowerBitSets {
    unsigned suspend;           // any of the suspend bits
    unsigned explicit_resume;   // the resuming / resume bits
    unsigned after_resume;      // AFTER_SYSTEM_RESUME, a resume only after a suspend was seen
};
struct PowerEvent {
    bool suspend = false;
    bool resume = false;
};

// The registration itself notifies once; anything this soon after it that is not an explicit resume is that notification.
constexpr uint64_t kPowerRegGraceUs = 2500000;

// The callback's `count` is the notifications since it last ran (1 for an ordinary event), so it says nothing about boot:
// only the time does.
inline PowerEvent power_event(const PowerBitSets& sets, unsigned bits, uint64_t now_us, uint64_t registered_us, bool saw_suspend) {
    PowerEvent e;
    const bool explicit_resume = (bits & sets.explicit_resume) != 0u;
    const bool in_grace = registered_us != 0u && now_us >= registered_us && now_us - registered_us < kPowerRegGraceUs;
    if (in_grace && !explicit_resume) return e;
    const bool has_suspend = (bits & sets.suspend) != 0u;
    const bool after = (bits & sets.after_resume) != 0u;
    // One notification can hold both halves of a short sleep (0x00401080 was logged on a console): a suspend and the wake after it.
    e.suspend = has_suspend && !explicit_resume;
    e.resume = explicit_resume || (after && (has_suspend || saw_suspend));
    return e;
}

}  // namespace plat
