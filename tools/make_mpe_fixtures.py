#!/usr/bin/env python3
"""make_mpe_fixtures.py - MPE test streams for the decoder of phase B
(docs/mpe-plan.md A8, B2: zynmpe's mpe_decode in Anton's input stage), made
here with what a decoder should make of them, so the decoder can be tested
against them (tests/mpe_test.py, tests/mpe_jack_test.py). No decoder here.

Each fixture (tests/fixtures/mpe/NAME.json) is
  {"name", "description",
   "events": [[time_ms, "B0 65 00"], ...]       the stream, one message each,
                                                 in time order (one port),
   "zones": [...],                               the zones the stream sets up
                                                 (MCM: RPN 6), as they end up,
   "notes": [{"n", "key", "channel", "zone", "on", "off", "velocity",
              "expression": [[time_ms, "pitch"|"pressure"|"timbre", value], ...]}],
   "master": [[time_ms, zone, kind, value], ...]  zone-wide (master channel)
                                                 expression, applying to the
                                                 zone's sounding notes}
by the reference model below (the MPE spec, v1.0, as zynthian's expander
reads it): a zone's member channels carry one note's expression each (the
newest note sounding on the channel when two share it); pitch bend on a
member is that note's pitch (semitones: bend / 8192 times the member pitch
bend range, 48 by default, RPN 0 sets it), channel pressure its pressure
(value / 127), CC 74 its timbre (value / 127); the master channel's (zone
1 is channel 1, zone 2 channel 16) apply to every note of the zone (pitch
range 2 by default); notes on the master channel are notes as any. MCM
(RPN 6 on a master channel, value the member count, 0 none) makes, changes
or ends a zone; an upper and a lower zone that overlap shrink the older.

    tools/make_mpe_fixtures.py          write tests/fixtures/mpe/*.json
    tools/make_mpe_fixtures.py --check  exit 1 when one is not what this makes

Standard library only; deterministic.
"""
import argparse
import json
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
OUT = REPO / "tests" / "fixtures" / "mpe"


def hexes(*b):
    return " ".join("%02X" % x for x in b)


class Stream:
    """a stream being written: messages at times (ms)"""

    def __init__(self):
        self.events = []

    def at(self, t, *b):
        self.events.append([round(t, 3), hexes(*b)])

    def rpn(self, t, channel, number, msb, lsb=None):
        c = channel - 1
        self.at(t, 0xB0 | c, 0x65, (number >> 7) & 0x7F)
        self.at(t, 0xB0 | c, 0x64, number & 0x7F)
        self.at(t, 0xB0 | c, 0x06, msb)
        if lsb is not None:
            self.at(t, 0xB0 | c, 0x26, lsb)

    def mcm(self, t, master, members):
        self.rpn(t, master, 6, members)

    def on(self, t, channel, key, velocity=100):
        self.at(t, 0x90 | (channel - 1), key, velocity)

    def off(self, t, channel, key, velocity=0):
        self.at(t, 0x80 | (channel - 1), key, velocity)

    def bend(self, t, channel, value):
        """value -8192 .. 8191"""
        v = max(0, min(16383, value + 8192))
        self.at(t, 0xE0 | (channel - 1), v & 0x7F, v >> 7)

    def pressure(self, t, channel, value):
        self.at(t, 0xD0 | (channel - 1), value)

    def timbre(self, t, channel, value):
        self.at(t, 0xB0 | (channel - 1), 74, value)


# --- the reference model ---

class Model:
    def __init__(self):
        # zones by master channel (1, 16): {"members": n, "memberRange": 48, "masterRange": 2}
        self.zones = {}
        self.rpn = {}       # channel: [msb, lsb] selected
        self.notes = []     # every note, in order of their ons
        self.sounding = []  # indices into notes
        self.master = []

    def zone_of(self, channel):
        """(master, is_master) of the zone a channel belongs to, or (None, False)"""
        for master, z in self.zones.items():
            if channel == master:
                return master, True
            if master == 1 and 2 <= channel <= 1 + z["members"]:
                return master, False
            if master == 16 and 15 - z["members"] < channel <= 15:
                return master, False
        return None, False

    def set_zone(self, master, members):
        if members == 0:
            self.zones.pop(master, None)
            return
        self.zones[master] = {"members": members, "memberRange": 48, "masterRange": 2}
        other = 16 if master == 1 else 1
        if other in self.zones:
            # the older zone shrinks to what is left (MPE 1.0, 2.2)
            left = 14 - members
            if left <= 0:
                del self.zones[other]
            else:
                self.zones[other]["members"] = min(self.zones[other]["members"], left)

    def newest_on(self, channel):
        for i in reversed(self.sounding):
            if self.notes[i]["channel"] == channel:
                return i
        return None

    def feed(self, t, text):
        b = [int(x, 16) for x in text.split()]
        status, channel = b[0] & 0xF0, (b[0] & 0x0F) + 1
        master, is_master = self.zone_of(channel)
        if status == 0xB0 and b[1] in (0x65, 0x64):
            sel = self.rpn.setdefault(channel, [127, 127])
            sel[0 if b[1] == 0x65 else 1] = b[2]
            return
        if status == 0xB0 and b[1] == 0x06:
            number = (self.rpn.get(channel, [127, 127])[0] << 7) | self.rpn.get(channel, [127, 127])[1]
            if number == 6 and channel in (1, 16):
                self.set_zone(channel, b[2])
            elif number == 0 and master:
                key = "masterRange" if is_master else "memberRange"
                self.zones[master][key] = b[2]
            return
        if status == 0x90 and b[2] > 0:
            self.notes.append({"n": len(self.notes) + 1, "key": b[1], "channel": channel,
                               "zone": {1: "lower", 16: "upper"}.get(master),
                               "on": t, "off": None, "velocity": b[2], "expression": []})
            self.sounding.append(len(self.notes) - 1)
            return
        if status == 0x80 or (status == 0x90 and b[2] == 0):
            # the oldest sounding note of the key on the channel
            for i in self.sounding:
                if self.notes[i]["channel"] == channel and self.notes[i]["key"] == b[1]:
                    self.notes[i]["off"] = t
                    self.sounding.remove(i)
                    break
            return
        kind, value = None, None
        if status == 0xE0:
            raw = (b[1] | (b[2] << 7)) - 8192
            rng = 48
            if master:
                rng = self.zones[master]["masterRange" if is_master else "memberRange"]
            kind, value = "pitch", round(raw / 8192.0 * rng, 4)
        elif status == 0xD0:
            kind, value = "pressure", round(b[1] / 127.0, 4)
        elif status == 0xB0 and b[1] == 74:
            kind, value = "timbre", round(b[2] / 127.0, 4)
        if kind is None:
            return
        if master is None:
            return  # a plain channel: the channel's, no note's
        if is_master:
            self.master.append([t, {1: "lower", 16: "upper"}[master], kind, value])
            return
        i = self.newest_on(channel)
        if i is not None:
            self.notes[i]["expression"].append([t, kind, value])

    def zones_json(self):
        out = []
        for master in sorted(self.zones):
            z = self.zones[master]
            members = (list(range(2, 2 + z["members"])) if master == 1
                       else list(range(15, 15 - z["members"], -1)))
            out.append({"zone": "lower" if master == 1 else "upper", "master": master,
                        "members": members, "memberRange": z["memberRange"],
                        "masterRange": z["masterRange"]})
        return out


# --- the streams ---

def glide(s, t, channel, start, end, ms, steps=8):
    for i in range(steps + 1):
        s.bend(t + ms * i / steps, channel, int(round(start + (end - start) * i / steps)))


def lower_zone():
    s = Stream()
    s.mcm(0, 1, 15)
    s.on(10, 2, 60, 90)
    s.pressure(20, 2, 40)
    s.timbre(25, 2, 64)
    glide(s, 30, 2, 0, 171, 80)    # a semitone up over 80 ms (48 st range)
    s.on(50, 3, 64, 80)
    s.pressure(60, 3, 100)
    s.bend(70, 1, 4096)             # the master: a semitone for the zone (2 st)
    s.off(200, 2, 60)
    s.off(220, 3, 64)
    return ("lower_zone", "MCM: a lower zone of 15 members (channels 2-16); two notes on member "
            "channels, each its own pressure, timbre and pitch glide; the master channel's "
            "bend for the zone", s)


def upper_zone():
    s = Stream()
    s.mcm(0, 16, 7)
    s.on(10, 15, 48)
    s.on(12, 14, 55)
    s.bend(20, 15, -2048)
    s.pressure(25, 14, 127)
    s.timbre(30, 16, 100)           # the master: timbre for the zone
    s.off(100, 15, 48)
    s.off(110, 14, 55)
    return ("upper_zone", "MCM: an upper zone of 7 members (channels 9-15, master 16); notes "
            "on the highest members first; a member's bend, pressure; the master's timbre",
            s)


def two_zones():
    s = Stream()
    s.mcm(0, 1, 7)
    s.mcm(1, 16, 7)
    s.on(10, 2, 36)
    s.on(11, 15, 84)
    s.pressure(20, 2, 50)
    s.pressure(21, 15, 70)
    s.bend(30, 1, 8191)             # lower master: +2 st for the lower zone only
    s.off(80, 2, 36)
    s.off(81, 15, 84)
    # the upper zone grows: the lower one shrinks to what is left
    s.mcm(100, 16, 10)
    s.on(110, 6, 40)
    s.off(150, 6, 40)
    return ("two_zones", "MCM: a lower and an upper zone of 7 members each; each zone's notes "
            "and its master's bend apart; then the upper zone grows to 10 members and the "
            "lower shrinks to 4 (channels 2-5; channel 6 is the upper zone's member from then on)", s)


def mcm_changes():
    s = Stream()
    s.mcm(0, 1, 15)
    s.on(10, 2, 60)
    s.pressure(20, 2, 30)
    s.off(30, 2, 60)
    # the zone ends: channel 2 is a plain channel again (no per-note expression)
    s.mcm(40, 1, 0)
    s.on(50, 2, 62)
    s.at(60, 0xD1, 90)              # channel pressure on a plain channel: no note's
    s.off(70, 2, 62)
    # the member pitch bend range set to 24 (RPN 0 on a member applies to all)
    s.mcm(80, 1, 15)
    s.rpn(81, 2, 0, 24)
    s.on(90, 3, 64)
    s.bend(95, 3, 8191)             # +24 st, not +48
    s.off(120, 3, 64)
    return ("mcm_changes", "MCM made, ended (MCM 0: plain MIDI, no per-note expression) and "
            "made again; RPN 0 on a member: the members' pitch bend range 24 semitones", s)


def glides():
    s = Stream()
    s.mcm(0, 1, 15)
    # three notes gliding at once, each its own way, pressure swelling
    for i, (ch, key, to) in enumerate([(2, 60, 341), (3, 64, -341), (4, 67, 85)]):
        s.on(10 + i, ch, key)
        glide(s, 20 + i, ch, 0, to, 200, steps=20)
        for k in range(11):
            s.pressure(20 + i + 20 * k, ch, min(127, 12 * k))
    for i, (ch, key) in enumerate([(2, 60), (3, 64), (4, 67)]):
        s.off(260 + i, ch, key)
    return ("glides", "Three notes gliding at once on their member channels (+2, -2 and "
            "+0.5 semitones over 200 ms, 48 st range), each its pressure swelling", s)


def same_pitch():
    s = Stream()
    s.mcm(0, 1, 15)
    # the same key on two member channels: two notes, each its own expression
    s.on(10, 2, 60, 100)
    s.on(20, 3, 60, 60)
    s.bend(30, 2, 1024)
    s.bend(31, 3, -1024)
    s.pressure(40, 2, 20)
    s.pressure(41, 3, 120)
    # the second ends first
    s.off(100, 3, 60)
    s.pressure(110, 2, 64)
    s.off(150, 2, 60)
    return ("same_pitch", "The same key (C4) on two member channels at once: two notes, each "
            "its own bend and pressure; the later one ends first, the earlier one's "
            "expression goes on", s)


def overflow():
    s = Stream()
    s.mcm(0, 1, 15)
    # twenty notes at once in a zone of fifteen members: the sender's
    # allocator reuses the oldest members (2, 3, 4, 5, 6) for notes 16-20
    for i in range(20):
        ch = 2 + (i % 15)
        s.on(10 + i, ch, 40 + i)
    # expression on every member channel: on 2-6 for the newest of the two
    # notes sharing it
    for ch in range(2, 17):
        s.pressure(50 + ch, ch, 8 * (ch - 1))
    for i in range(20):
        ch = 2 + (i % 15)
        s.off(100 + i, ch, 40 + i)
    return ("overflow", "Twenty notes at once in a zone of fifteen members: notes 16-20 share "
            "channels 2-6 with notes 1-5 (the sender's voices stolen without a note off); a "
            "member's expression is the newest note's on it", s)


STREAMS = [lower_zone, upper_zone, two_zones, mcm_changes, glides, same_pitch, overflow]


def fixture(make):
    name, description, s = make()
    events = sorted(s.events, key=lambda e: e[0])
    m = Model()
    for t, text in events:
        m.feed(t, text)
    return name, {"name": name, "description": description, "events": events,
                  "zones": m.zones_json(), "notes": m.notes, "master": m.master}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    stale = []
    for make in STREAMS:
        name, data = fixture(make)
        text = json.dumps(data, indent=1) + "\n"
        path = OUT / (name + ".json")
        if args.check:
            if not path.exists() or path.read_text(encoding="utf-8") != text:
                stale.append(str(path.relative_to(REPO)))
        else:
            OUT.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
            print(path.relative_to(REPO))
    if stale:
        print("not what tools/make_mpe_fixtures.py makes: %s" % ", ".join(stale), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
