/* ******************************************************************************
 * ZYNTHIAN PROJECT: zynmpe, a shared MPE library: the zones of an MPE input (see mpe_zones.h)
 *
 * Copyright (C) 2026 Hannes Janetzek
 *
 * ******************************************************************************
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 3 of
 * the License, or any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * For a full copy of the GNU General Public License see the LICENSE.txt file.
 *
 * ******************************************************************************/

#include "mpe_zones.h"

#include <math.h>
#include <string.h>

void mpe_zones_init(mpe_zones* z, double plain_range, double member_range) {
    memset(z, 0, sizeof *z);
    z->plain_range = plain_range;
    z->member_range = member_range;
    memset(z->rpn_msb, 127, sizeof z->rpn_msb);
    memset(z->rpn_lsb, 127, sizeof z->rpn_lsb);
    mpe_zones_update(z);
}

void mpe_zones_set_ranges(mpe_zones* z, double plain_range, double member_range) {
    z->plain_range = plain_range;
    z->member_range = member_range;
}

/* The roles (the masters 0 and 15, their member channels: the lower zone's first, the upper's on the channels it
   leaves) and bend ranges. (Built apart, then copied: a reader in another thread, e.g. the router's callback while
   the zones are set, sees the old roles or the new ones channel by channel, never all plain in between) */
void mpe_zones_update(mpe_zones* z) {
    uint8_t role[16];
    memset(role, MPE_ROLE_PLAIN, sizeof role);
    if (z->zones & MPE_ZONE_LOWER) {
        role[0] = MPE_ROLE_MASTER;
        for (int c = 1; c <= z->lower_members && c < 16; ++c)
            role[c] = MPE_ROLE_MEMBER;
    }
    if (z->zones & MPE_ZONE_UPPER) {
        role[15] = MPE_ROLE_MASTER;
        for (int c = 15 - z->upper_members; c < 15; ++c)
            if (c >= 0 && role[c] != MPE_ROLE_MASTER)
                role[c] = MPE_ROLE_MEMBER;
    }
    memcpy(z->role, role, sizeof role);
    for (int c = 0; c < 16; ++c)
        z->bend_range[c] = role[c] == MPE_ROLE_MEMBER ? z->member_range : z->plain_range;
}

void mpe_zones_set(mpe_zones* z, int lower_members, int upper_members) {
    lower_members = lower_members < 0 ? 0 : lower_members > 15 ? 15 : lower_members;
    upper_members = upper_members < 0 ? 0 : upper_members > 15 ? 15 : upper_members;
    z->lower_members = (uint8_t)lower_members;
    z->upper_members = (uint8_t)upper_members;
    z->zones = (uint8_t)((lower_members ? MPE_ZONE_LOWER : 0) | (upper_members ? MPE_ZONE_UPPER : 0));
    mpe_zones_update(z);
}

void mpe_zones_set_mode(mpe_zones* z, int mode) {
    switch (mode) {
    case MPE_MODE_PLAIN:
        z->zones = 0;
        break;
    case MPE_MODE_LOWER:
        z->zones = MPE_ZONE_LOWER;
        z->lower_members = 15;
        z->upper_members = 0;
        break;
    case MPE_MODE_UPPER:
        z->zones = MPE_ZONE_UPPER;
        z->lower_members = 0;
        z->upper_members = 15;
        break;
    case MPE_MODE_BOTH:
        if (z->zones != MPE_ZONE_BOTH) {
            z->zones = MPE_ZONE_BOTH;
            z->lower_members = z->upper_members = 7;
        }
        break;
    default:
        return;
    }
    mpe_zones_update(z);
}

int mpe_zones_mcm(mpe_zones* z, uint8_t chan, int members) {
    uint8_t was[3] = {z->zones, z->lower_members, z->upper_members};
    members = members < 0 ? 0 : members > 15 ? 15 : members;
    if ((chan & 0x0F) == 0) {
        z->lower_members = (uint8_t)members;
        z->zones = (uint8_t)(members ? (z->zones | MPE_ZONE_LOWER) : (z->zones & ~MPE_ZONE_LOWER));
        if ((z->zones & MPE_ZONE_UPPER) && z->lower_members + z->upper_members > 14)
            z->upper_members = (uint8_t)(members >= 14 ? 0 : 14 - members);
        if (!z->upper_members)
            z->zones &= (uint8_t)~MPE_ZONE_UPPER;
    } else {
        z->upper_members = (uint8_t)members;
        z->zones = (uint8_t)(members ? (z->zones | MPE_ZONE_UPPER) : (z->zones & ~MPE_ZONE_UPPER));
        if ((z->zones & MPE_ZONE_LOWER) && z->lower_members + z->upper_members > 14)
            z->lower_members = (uint8_t)(members >= 14 ? 0 : 14 - members);
        if (!z->lower_members)
            z->zones &= (uint8_t)~MPE_ZONE_LOWER;
    }
    mpe_zones_update(z);
    return was[0] != z->zones || was[1] != z->lower_members || was[2] != z->upper_members;
}

/* RPN 0's data entry on channel c: semis (CC 6), else the cents of the range it has (CC 38, cents >= 0). On a member
   channel every member channel of its zone gets it (MPE 1.0, MMA RP-053 §2.4: "Channels within the same Zone are
   not permitted to have different Pitch Bend Sensitivity values. A receiver must apply the last Pitch Bend
   Sensitivity message received on any Member Channel to all Member Channels in the Zone"); on a master (its zone's
   master range, the same section) or plain channel only that channel. Returns MPE_CC_RANGE if a range changed */
static int bend_range_rpn(mpe_zones* z, int c, int semis, int cents) {
    double r = semis >= 0 ? (double)semis : floor(z->bend_range[c]) + cents / 100.0;
    int changed = 0;
    if (z->role[c] != MPE_ROLE_MEMBER) {
        changed = z->bend_range[c] != r;
        z->bend_range[c] = r;
    } else {
        int zone = mpe_zones_zone_of(z, (uint8_t)c);
        for (int k = 0; k < 16; ++k)
            if (z->role[k] == MPE_ROLE_MEMBER && mpe_zones_zone_of(z, (uint8_t)k) == zone) {
                changed |= z->bend_range[k] != r;
                z->bend_range[k] = r;
            }
    }
    return changed ? MPE_CC_RANGE : 0;
}

int mpe_zones_cc(mpe_zones* z, uint8_t chan, uint8_t cc, uint8_t value) {
    int c = chan & 0x0F;
    value &= 0x7F;
    switch (cc & 0x7F) {
    case 101:
        z->rpn_msb[c] = value;
        return MPE_CC_RPN;
    case 100:
        z->rpn_lsb[c] = value;
        return MPE_CC_RPN;
    case 99:
    case 98:
        z->rpn_msb[c] = z->rpn_lsb[c] = 127;
        return MPE_CC_RPN;
    case 6:
        if (z->rpn_msb[c] == 0 && z->rpn_lsb[c] == 6) {
            int r = MPE_CC_MCM;
            if (z->learn && (c == 0 || c == 15)) {
                /* (an MCM sets the ranges again, MPE 1.0 §2.4, even one that leaves the zones as they are) */
                double was[16];
                memcpy(was, z->bend_range, sizeof was);
                if (mpe_zones_mcm(z, (uint8_t)c, value))
                    r |= MPE_CC_ZONES;
                if (memcmp(was, z->bend_range, sizeof was))
                    r |= MPE_CC_RANGE;
            }
            return r;
        }
        if (z->rpn_msb[c] == 0 && z->rpn_lsb[c] == 0)
            return MPE_CC_RPN | bend_range_rpn(z, c, value, 0);
        return MPE_CC_RPN;
    case 38:
        if (z->rpn_msb[c] == 0 && z->rpn_lsb[c] == 0)
            return MPE_CC_RPN | bend_range_rpn(z, c, -1, value);
        return MPE_CC_RPN;
    default:
        return MPE_CC_OTHER;
    }
}

void mpe_zones_mark(mpe_zones* z, uint8_t chan, int master) {
    int c = chan & 0x0F;
    if (master) {
        if (z->role[c] == MPE_ROLE_MASTER)
            return;
        int bit = c == 15 ? MPE_ZONE_UPPER : MPE_ZONE_LOWER;
        /* (the members the other zone leaves: at most 14 in both, none if it has 14 or more) */
        if (bit == MPE_ZONE_LOWER && !z->lower_members)
            z->lower_members = !(z->zones & MPE_ZONE_UPPER) ? 15 : z->upper_members >= 14 ? 0 : (uint8_t)(14 - z->upper_members);
        if (bit == MPE_ZONE_UPPER && !z->upper_members)
            z->upper_members = !(z->zones & MPE_ZONE_LOWER) ? 15 : z->lower_members >= 14 ? 0 : (uint8_t)(14 - z->lower_members);
        z->zones |= (uint8_t)bit;
        mpe_zones_update(z);
    } else if (z->role[c] == MPE_ROLE_PLAIN) {
        z->role[c] = MPE_ROLE_MEMBER;
        z->bend_range[c] = z->member_range;
    }
}
