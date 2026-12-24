/* ******************************************************************************
 * ZYNTHIAN PROJECT: zynmpe, a shared MPE library: the zones of an MPE input
 *
 * An MPE input's zones (docs/zynmpe.md "mpe_zones"; the MIDI Polyphonic Expression spec, MMA RP-053): the lower zone
 * (its master channel 1, member channels from 2 up) and the upper zone (its master channel 16, member channels from 15
 * down), each with 1..15 member channels or none. Channels here are 0..15 (MIDI's 1..16).
 *
 * - Set them (mpe_zones_set, mpe_zones_set_mode) or learn them from the input's MPE configuration messages (MCM: RPN
 *   6 on channel 1 for the lower zone, on 16 for the upper; its data entry the member count, 0 ends the zone), fed
 *   with mpe_zones_cc. An MCM that makes the two zones overlap shrinks the other one (MPE: at most 14 member channels
 *   in both), a zone shrunk to nothing ends.
 * - A channel's role (plain: not in a zone, member, master) and zone (lower, upper), each channel's pitch bend range
 *   in semitones: a member's the members' range, the rest the plain range; RPN 0 (pitch bend sensitivity, its data
 *   entry's semitones and cents) until the zones change: on a member channel every member channel of its zone (MPE
 *   1.0 §2.4: "A receiver must apply the last Pitch Bend Sensitivity message received on any Member Channel to all
 *   Member Channels in the Zone"), on a master or plain channel that channel's own.
 * - mpe_zones_mark: what a source that knows the zones says about a message (the router's ring flags): a master's
 *   message makes its zone known, a member's its channel a member.
 *
 * Used by zynmod's MPE expander (its input, through mpe_decode), zyncoder's ZynMidiRouter (an MPE device's zones,
 * learned from its MCM: a byte-identical copy in zyncoder, checked by tests/native/zynmpe/test_zynmpe.py) and Anton
 * (a vendored copy). Plain C, fixed-size state, no allocation, no locks; usable from C++.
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

#ifndef ZYNMPE_ZONES_H
#define ZYNMPE_ZONES_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The zones (mpe_zones.zones: bits) */
enum { MPE_ZONE_LOWER = 1, MPE_ZONE_UPPER = 2, MPE_ZONE_BOTH = 3 };
/* A channel's role */
enum { MPE_ROLE_PLAIN = 0, MPE_ROLE_MEMBER = 1, MPE_ROLE_MASTER = 2 };
/* Zone modes (mpe_zones_set_mode): none (plain input), the lower zone (15 members), the upper (15 members), both
   (7 + 7 unless both are there already) */
enum { MPE_MODE_PLAIN = 0, MPE_MODE_LOWER = 1, MPE_MODE_UPPER = 2, MPE_MODE_BOTH = 3 };
/* mpe_zones_cc's result: a kind (MPE_CC_KIND: OTHER, RPN, MCM) with the change bits (MPE_CC_CHANGES: ZONES, RANGE) */
enum {
    MPE_CC_OTHER = 0,       /* not RPN / NRPN traffic: the caller's */
    MPE_CC_RPN = 1,         /* RPN / NRPN traffic (a parameter number, a data entry; RPN 0 sets the bend range) */
    MPE_CC_MCM = 2,         /* an MCM's data entry (applied while learning, on channel 1 or 16) */
    MPE_CC_ZONES = 4,       /* bit: the zones changed (an MCM applied: zones, lower_members, upper_members) */
    MPE_CC_RANGE = 8        /* bit: a channel's bend range changed (RPN 0's data entry; an MCM resets them) */
};
#define MPE_CC_KIND(r) ((r) & 3)
#define MPE_CC_CHANGES(r) ((r) & (MPE_CC_ZONES | MPE_CC_RANGE))
/* The pitch bend ranges a new zone's channels start with (MPE: members 48 semitones, masters 2) */
#define MPE_MEMBER_BEND_RANGE 48.0
#define MPE_MASTER_BEND_RANGE 2.0

typedef struct {
    uint8_t zones;              /* MPE_ZONE_* bits: the zones there are */
    uint8_t lower_members;      /* the lower zone's member channels (1..lower_members) */
    uint8_t upper_members;      /* the upper zone's (15 - upper_members..14) */
    uint8_t learn;              /* 1: an MCM on channel 1 or 16 sets its zone (mpe_zones_cc) */
    uint8_t role[16];           /* each channel's MPE_ROLE_* */
    uint8_t rpn_msb[16], rpn_lsb[16];   /* each channel's selected RPN (127 127: none, or an NRPN) */
    double plain_range;         /* the bend range of plain and master channels (semitones) */
    double member_range;        /* the bend range of member channels */
    double bend_range[16];      /* each channel's bend range now (semitones) */
} mpe_zones;

/* No zones (plain), not learning; the bend ranges plain and member (semitones) */
void mpe_zones_init(mpe_zones* z, double plain_range, double member_range);
/* The bend ranges the channels get at the next change of the zones (mpe_zones_update applies them now) */
void mpe_zones_set_ranges(mpe_zones* z, double plain_range, double member_range);
/* The zones by their member channels (0..15 each; 0: no zone): the roles and bend ranges again */
void mpe_zones_set(mpe_zones* z, int lower_members, int upper_members);
/* The zones of a mode (MPE_MODE_*): the roles and bend ranges again */
void mpe_zones_set_mode(mpe_zones* z, int mode);
/* The zones as set (zones, lower_members, upper_members changed by hand): the roles and bend ranges again */
void mpe_zones_update(mpe_zones* z);
/* An MCM's zone (chan 0: the lower zone, 15: the upper) with that many member channels (0: the zone ends; more than
   15: 15); the other zone shrinks if they overlap. Returns 1 if the zones changed, else 0 */
int mpe_zones_mcm(mpe_zones* z, uint8_t chan, int members);
/* A control change on a channel (0..15): the RPN / NRPN selection (CC 101, 100; 99, 98 deselect), its data entry
   (CC 6, 38): RPN 6 an MCM (applied while z->learn and on channel 1 or 16), RPN 0 the bend range (a member's: its
   zone's member channels'; a master's or plain channel's: its own). Returns MPE_CC_* (a kind with the change
   bits ZONES, RANGE: what this data entry changed) */
int mpe_zones_cc(mpe_zones* z, uint8_t chan, uint8_t cc, uint8_t value);
/* A message's role as its source says (the router's ZYNRING_MIDI_MPE flags): master 1, a master channel's message
   (its zone becomes known: 15 members, or what the other zone leaves), 0 a member's (a plain channel becomes a
   member) */
void mpe_zones_mark(mpe_zones* z, uint8_t chan, int master);

/* A channel's role (MPE_ROLE_*) */
static inline int mpe_zones_role(const mpe_zones* z, uint8_t chan) {
    return z->role[chan & 0x0F];
}
/* Whether a channel is in a zone (its master or a member) */
static inline int mpe_zones_in_zone(const mpe_zones* z, uint8_t chan) {
    return z->role[chan & 0x0F] != MPE_ROLE_PLAIN;
}
/* A channel's zone (0 lower, 1 upper): a master's own, a member's by the zones' member channels (a plain channel's:
   the lower zone, the upper if that is the only one) */
static inline int mpe_zones_zone_of(const mpe_zones* z, uint8_t chan) {
    chan &= 0x0F;
    if (chan == 0)
        return 0;
    if (chan == 15 && (z->zones & MPE_ZONE_UPPER))
        return 1;
    if ((z->zones & MPE_ZONE_BOTH) == MPE_ZONE_BOTH)
        return chan > z->lower_members ? 1 : 0;
    return (z->zones & MPE_ZONE_UPPER) ? 1 : 0;
}
/* The zones as lower_members | upper_members << 8 (zyncoder's zmip_get_mpe_zones) */
static inline int mpe_zones_get(const mpe_zones* z) {
    return ((z->zones & MPE_ZONE_LOWER) ? z->lower_members : 0) | ((z->zones & MPE_ZONE_UPPER) ? z->upper_members << 8 : 0);
}

#ifdef __cplusplus
}
#endif

#endif
