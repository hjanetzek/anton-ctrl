/*
 * lanes.h - anton.lv2's modulation outputs (docs/lv2-plugin-plan.md §4,
 * P3): four lanes, each a CV output port (lane_1 .. lane_4, rendered per
 * sample in run()) and an output control port (lane_1_value ..: the value at
 * the block's last frame). A preset feeds lane N with a modulation target
 * {output = N} (the firmware's lane "outN" of the instance's slot,
 * firmware-mk1/LUA-API.md). The ranges are fixed (the TTL's lv2:minimum and
 * lv2:maximum): lanes 1 and 2 bipolar, 3 and 4 unipolar.
 */
#pragma once

#include <stdint.h>

namespace antonlanes
{

const int OUTPUTS = 4;

/* the ports' ranges (anton.ttl's, the firmware's outputBipolar) */
inline float minimum(int lane) /* 0-3 */
{
    return lane < 2 ? -1.0f : 0.0f;
}
inline float maximum(int)
{
    return 1.0f;
}

/* the LANES section's entry of a lane (docs/lv2-shm-protocol.md §3.7) */
struct Info {
    bool active = false; /* the preset feeds it (its lane "outN" exists) */
    char name[48] = "";  /* the target's name (anton_lanes "label"), else "" */
};

} // namespace antonlanes
