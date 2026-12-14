#!/usr/bin/env python3
"""make_presets.py - the bank of modulation presets shipped with Anton
(presets/Automation/*.eproj, presets/README.md) made from their sources:
the layouts here, the Lua in tools/presets/ (common.lua, lfo.lua and each
preset's own), written as editor projects (.eproj, schemaVersion 3, an mk2
layout) with the Lua inside.

    tools/make_presets.py            write presets/Automation/*.eproj
    tools/make_presets.py --check    exit 1 when a written file is not what
                                     the sources make (tests/presets_test.py)

The controls are virtual parameters (their values are the preset's, saved
with the state); each preset's MIDI CC output is a hidden control (CC 7 bit
on a device of its own) the modulation drives. Standard library only; the
output is deterministic (ids from the names).
"""
import argparse
import json
import sys
import textwrap
import uuid
from pathlib import Path

sys.dont_write_bytecode = True

REPO = Path(__file__).resolve().parent.parent
SOURCES = REPO / "tools" / "presets"
OUT = REPO / "presets" / "Automation"
NAMESPACE = uuid.UUID("6d0f4a52-3c1e-4f43-9a2c-a17f2a1b9e01")

WHITE, RED, ORANGE, BLUE, GREEN, PURPLE = "FFFFFF", "F45C51", "F49500", "529DEC", "03A598", "C44795"

SHAPES = ["Sine", "Triangle", "Saw", "Ramp", "Square", "Random", "Smooth"]
DIVISIONS = ["4 bars", "2 bars", "1 bar", "1/2.", "1/2", "1/2T", "1/4.", "1/4", "1/4T", "1/8.",
             "1/8", "1/8T", "1/16.", "1/16", "1/16T"]
STEP_DIVISIONS = ["1/32", "1/16T", "1/16", "1/16.", "1/8T", "1/8", "1/8.", "1/4T", "1/4", "1/4.",
                  "1/2", "1 bar"]


def fader(ref, name, color, lo, hi, default, formatter=None, function="onParam"):
    value = {"id": "value", "min": lo, "max": hi, "defaultValue": default,
             "message": {"type": "virtual", "deviceId": 1, "parameterNumber": ref, "min": 0,
                         "max": hi - lo}}
    if formatter:
        value["formatter"] = formatter
    if function:
        value["function"] = function
    return {"reference": ref, "type": "fader", "name": name, "color": color, "visible": True,
            "values": [value], "low": lo}


def choice(ref, name, color, items, default, function="onParam"):
    value = {"id": "value", "min": 0, "max": len(items) - 1, "defaultValue": default,
             "function": function,
             "message": {"type": "virtual", "deviceId": 1, "parameterNumber": ref, "min": 0,
                         "max": len(items) - 1},
             "textValues": [{"value": i, "label": label} for i, label in enumerate(items)]}
    return {"reference": ref, "type": "list", "name": name, "color": color, "visible": True,
            "values": [value]}


def pad(ref, name, color, mode="toggle", function="onParam"):
    value = {"id": "value", "defaultValue": "off", "function": function,
             "message": {"type": "virtual", "deviceId": 1, "parameterNumber": ref, "offValue": 0,
                         "onValue": 1}}
    return {"reference": ref, "type": "pad", "mode": mode, "name": name, "color": color,
            "visible": True, "values": [value]}


def scope(ref, color, span, vspan):
    return {"reference": ref, "type": "custom", "name": "Scope", "color": color, "visible": True,
            "span": span, "vspan": vspan}


def cc_out(ref, device, number):
    """the hidden control the modulation's CC output drives (hidden: no knob
    of its cell's is its, the page gives none to a hidden control)"""
    return {"reference": ref, "type": "fader", "name": "CC Out", "color": WHITE, "visible": False,
            "values": [{"id": "value", "min": 0, "max": 127, "defaultValue": 0,
                        "message": {"type": "cc7", "deviceId": device, "parameterNumber": number,
                                    "min": 0, "max": 127}}]}


def label(ref, name, color, span):
    return {"reference": ref, "type": "label", "name": name, "color": color, "span": span}


def midi_cc(first, color, number):
    """Send CC, CC Num, CC Ch: three controls from reference first"""
    return [pad(first, "Send CC", color),
            fader(first + 1, "CC Num", color, 0, 127, number),
            fader(first + 2, "CC Ch", color, 1, 16, 1)]


def lfo_controls(base, color, cc_number, shape=0, rate=566):
    """the twelve controls of an LFO (two rows): references base+1 .. base+12
    (RATE 566: 1.00 Hz)"""
    return [
        [choice(base + 1, "Shape", color, SHAPES, shape),
         fader(base + 2, "Rate", color, 0, 1000, rate, "fmtRate"),
         pad(base + 3, "Sync", color),
         choice(base + 4, "Division", color, DIVISIONS, DIVISIONS.index("1/4")),
         fader(base + 5, "Depth", color, 0, 100, 100, "fmtPercent"),
         fader(base + 6, "Offset", color, -100, 100, 0, "fmtSigned")],
        [fader(base + 7, "Phase", color, 0, 359, 0, "fmtDegrees"),
         fader(base + 8, "Width", color, 1, 99, 50, "fmtPercent"),
         choice(base + 9, "Retrig", color, ["Free", "Note"], 0)]
        + midi_cc(base + 10, WHITE, cc_number),
    ]


# each preset: name, page name, description, Lua sources, devices, and its
# rows: (row, column, tile) for controls, labels in the band above a row
def basic_lfo():
    rows = lfo_controls(0, BLUE, 1)
    grid = [(0, c, t) for c, t in enumerate(rows[0])] + [(1, c, t) for c, t in enumerate(rows[1])]
    grid += [(2, 0, scope(40, BLUE, 6, 3)), (5, 5, cc_out(13, 2, 1))]
    labels = [(0, 0, label(50, "LFO", BLUE, 4)), (0, 4, label(51, "Level", BLUE, 2)),
              (1, 0, label(52, "Shape", BLUE, 3)), (1, 3, label(53, "MIDI CC", WHITE, 3)),
              (2, 0, label(54, "Scope", BLUE, 6))]
    return {
        "name": "Basic LFO", "page": "LFO", "sources": ["lfo.lua", "basic_lfo.lua", "lfo_main.lua"],
        "description": "An LFO on the lane \"LFO\" (-1..1): seven shapes, a rate in Hz or synced "
                       "to the transport, depth, offset, phase, pulse width, a restart on each "
                       "note, and an optional MIDI CC output.",
        "devices": [("Controls", 1), ("CC Out", 1)],
        "grid": grid, "labels": labels,
    }


def dual_lfo():
    # LFO 2 a slower triangle (RATE 466: 0.50 Hz)
    one, two = lfo_controls(0, BLUE, 1), lfo_controls(20, ORANGE, 74, shape=1, rate=466)
    grid = []
    for r, row in enumerate(one + two):
        grid += [(r, c, t) for c, t in enumerate(row)]
    grid += [(4, 0, scope(40, WHITE, 6, 1)), (5, 4, cc_out(13, 2, 1)), (5, 5, cc_out(33, 3, 74))]
    labels = [(0, 0, label(50, "LFO 1", BLUE, 4)), (0, 4, label(51, "Level", BLUE, 2)),
              (1, 0, label(52, "Shape", BLUE, 3)), (1, 3, label(53, "MIDI CC", WHITE, 3)),
              (2, 0, label(54, "LFO 2", ORANGE, 4)), (2, 4, label(55, "Level", ORANGE, 2)),
              (3, 0, label(56, "Shape", ORANGE, 3)), (3, 3, label(57, "MIDI CC", WHITE, 3)),
              (4, 0, label(58, "Scope", WHITE, 6))]
    return {
        "name": "Dual LFO", "page": "Dual LFO",
        "sources": ["lfo.lua", "dual_lfo.lua", "lfo_main.lua"],
        "description": "Two independent LFOs on the lanes \"LFO 1\" and \"LFO 2\" (-1..1), each "
                       "with the controls of Basic LFO and its own MIDI CC output.",
        "devices": [("Controls", 1), ("CC Out 1", 1), ("CC Out 2", 1)],
        "grid": grid, "labels": labels,
    }


def envelope():
    grid = [
        (0, 0, fader(1, "Attack", GREEN, 0, 1000, 250, "fmtTime")),
        (0, 1, fader(2, "Decay", GREEN, 0, 1000, 600, "fmtTime")),
        (0, 2, fader(3, "Sustain", GREEN, 0, 100, 70, "fmtPercent")),
        (0, 3, fader(4, "Release", GREEN, 0, 1000, 700, "fmtTime")),
        (0, 4, fader(5, "Velocity", GREEN, 0, 100, 0, "fmtPercent")),
        (0, 5, choice(6, "Channel", GREEN, ["Any"] + [str(c) for c in range(1, 17)], 0)),
        (1, 0, pad(7, "Trigger", GREEN, mode="momentary", function="onTrigger")),
        (1, 1, pad(11, "Legato", GREEN)),
    ]
    grid += [(1, 3 + i, t) for i, t in enumerate(midi_cc(8, WHITE, 74))]
    grid += [(2, 0, scope(40, GREEN, 6, 3)), (5, 5, cc_out(13, 2, 74))]
    labels = [(0, 0, label(50, "ADSR", GREEN, 4)), (0, 4, label(51, "Notes", GREEN, 2)),
              (1, 0, label(52, "Manual", GREEN, 1)), (1, 1, label(55, "Notes", GREEN, 1)),
              (1, 3, label(53, "MIDI CC", WHITE, 3)), (2, 0, label(54, "Scope", GREEN, 6))]
    return {
        "name": "Envelope", "page": "Envelope", "sources": ["envelope.lua"],
        "description": "An ADSR envelope on the lane \"Env\" (0..1), triggered by the notes "
                       "into the preset (any channel or one), with a velocity amount, legato (no "
                       "new attack while a note is held), a manual trigger and an optional MIDI "
                       "CC output.",
        "devices": [("Controls", 1), ("CC Out", 1)],
        "grid": grid, "labels": labels,
    }


STEP_DEFAULTS = [100, 25, 50, 0, 75, 25, 50, 0, 100, 50, 75, 25, 50, 0, 75, 25]


def steps():
    grid = []
    for i in range(16):
        grid.append((i // 6, i % 6, fader(i + 1, str(i + 1), PURPLE, 0, 100, STEP_DEFAULTS[i],
                                          "fmtPercent")))
    grid += [(3, 0, fader(17, "Length", PURPLE, 1, 16, 16)),
             (3, 1, choice(18, "Division", PURPLE, STEP_DIVISIONS, STEP_DIVISIONS.index("1/16"))),
             (3, 2, fader(19, "Glide", PURPLE, 0, 100, 0, "fmtPercent"))]
    grid += [(3, 3 + i, t) for i, t in enumerate(midi_cc(20, WHITE, 74))]
    grid += [(2, 5, cc_out(23, 2, 74)), (4, 0, scope(40, PURPLE, 6, 1))]
    labels = [(0, 0, label(50, "Steps", PURPLE, 6)), (3, 0, label(51, "Pattern", PURPLE, 3)),
              (3, 3, label(52, "MIDI CC", WHITE, 3)), (4, 0, label(53, "Scope", PURPLE, 6))]
    return {
        "name": "Steps", "page": "Steps", "sources": ["steps.lua"],
        "description": "A step sequence of up to 16 steps on the lane \"Steps\" (0..1), synced "
                       "to the transport, with its length, the step's division, glide and an "
                       "optional MIDI CC output.",
        "devices": [("Controls", 1), ("CC Out", 1)],
        "grid": grid, "labels": labels,
    }


def random_preset():
    grid = [
        (0, 0, fader(1, "Rate", RED, 0, 1000, 767, "fmtRate")),
        (0, 1, pad(2, "Sync", RED)),
        (0, 2, choice(3, "Division", RED, DIVISIONS, DIVISIONS.index("1/8"))),
        (0, 3, fader(4, "Smooth", RED, 0, 100, 0, "fmtPercent")),
        (0, 4, fader(5, "Depth", RED, 0, 100, 100, "fmtPercent")),
        (0, 5, fader(6, "Offset", RED, -100, 100, 0, "fmtSigned")),
        (1, 0, fader(7, "Seed", RED, 1, 999, 1)),
        (1, 1, choice(8, "Retrig", RED, ["Free", "Note"], 0)),
        (1, 2, cc_out(13, 2, 1)),
    ]
    grid += [(1, 3 + i, t) for i, t in enumerate(midi_cc(10, WHITE, 1))]
    grid += [(2, 0, scope(40, RED, 6, 3))]
    labels = [(0, 0, label(50, "Random", RED, 4)), (0, 4, label(51, "Level", RED, 2)),
              (1, 0, label(52, "Sequence", RED, 2)), (1, 3, label(53, "MIDI CC", WHITE, 3)),
              (2, 0, label(54, "Scope", RED, 6))]
    return {
        "name": "Random", "page": "Random", "sources": ["lfo.lua", "random.lua", "lfo_main.lua"],
        "description": "Random values on the lane \"Random\" (-1..1): sample and hold, smoothed "
                       "as far as asked, free or synced, a seed (the same seed, the same "
                       "sequence), a restart on each note, and an optional MIDI CC output.",
        "devices": [("Controls", 1), ("CC Out", 1)],
        "grid": grid, "labels": labels,
    }


PRESETS = [("Basic_LFO", basic_lfo), ("Dual_LFO", dual_lfo), ("Envelope", envelope),
           ("Steps", steps), ("Random", random_preset)]

HEADER = """-- {name}: one of the modulation presets shipped with Anton
-- (presets/Automation, presets/README.md). Made by tools/make_presets.py from
-- tools/presets/*.lua: edit those, not this.
--
{description}
--
-- Needs Anton's modulation engine (the `modulation` module); on a unit
-- without it the preset says so and does nothing.
--
-- Copyright (C) 2026 the Anton authors. Free software under the GNU General
-- Public License, version 3 (GPL-3.0-only), as the rest of Anton.
"""


def lua_for(spec, tiles):
    low = {t["reference"]: t["low"] for t in tiles if t.get("low")}
    description = "\n".join("-- " + line for line in textwrap.wrap(spec["description"], 76))
    parts = [HEADER.format(name=spec["name"], description=description),
             "local LOW = { " + ", ".join("[%d] = %d" % kv for kv in sorted(low.items()))
             + " } -- the controls whose range does not start at 0\n"]
    for name in ["common.lua"] + spec["sources"]:
        parts.append((SOURCES / name).read_text(encoding="utf-8"))
    return "\n".join(parts)


def project(key, spec):
    def tile_id(ref):
        return str(uuid.uuid5(NAMESPACE, "%s/%d" % (key, ref)))

    tiles, slots = [], []
    for kind, entries in (("control", spec["grid"]), ("label", spec["labels"])):
        for row, column, tile in entries:
            tile = dict(tile)
            tile.pop("low", None)
            tile["id"] = tile_id(tile["reference"])
            if tile.get("type") != "label":
                tile["deviceId"] = 1
            tiles.append(tile)
            band = 2 * row + (1 if kind == "control" else 0)
            slot = band * 6 + column
            slots.append({"id": slot, "tile": {"id": tile_id(1000 + tile["reference"]),
                                               "slotId": slot, "type": "ref",
                                               "tileId": tile["id"]}})
    every = [t for _, _, t in spec["grid"]]
    devices = [{"id": i + 1, "name": name, "port": port, "channel": 1,
                "instrumentId": "generic-controls"}
               for i, (name, port) in enumerate(spec["devices"])]
    return {
        "schemaVersion": 3,
        "presetVersion": 3,
        "targetDevice": "mk2",
        "id": "anton-" + key.lower().replace("_", "-"),
        "name": spec["name"],
        "description": spec["description"],
        "lua": lua_for(spec, every),
        "routerLua": "",
        "devices": devices,
        "tiles": sorted(tiles, key=lambda t: t["reference"]),
        "categories": [],
        "layouts": [{
            "id": "mk2-6x6", "targetDevice": "mk2", "name": "6x6",
            "slots": sorted(slots, key=lambda s: s["id"]),
            "pages": {"1": {"id": "1", "name": spec["page"]}},
        }],
        "firstPageId": 1,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    stale = []
    for key, make in PRESETS:
        text = json.dumps(project(key, make()), indent=1, ensure_ascii=False) + "\n"
        path = OUT / (key + ".eproj")
        if args.check:
            if not path.exists() or path.read_text(encoding="utf-8") != text:
                stale.append(str(path.relative_to(REPO)))
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
            print("%s" % path.relative_to(REPO))
    if stale:
        print("not what tools/make_presets.py makes: %s" % ", ".join(stale), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
