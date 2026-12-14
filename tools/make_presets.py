#!/usr/bin/env python3
"""make_presets.py - the banks of presets shipped with Anton
(presets/Automation/*.eproj: modulation sources; presets/Sequencer/*.eproj:
note patterns; presets/README.md) made from their sources: the layouts
here, the Lua in tools/presets/ (common.lua, lfo.lua, sequencer.lua and each
preset's own), written as editor projects (.eproj, schemaVersion 3, an mk2
layout of one page or more) with the Lua inside.

    tools/make_presets.py            write presets/*/*.eproj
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
OUT = REPO / "presets"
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


def pad(ref, name, color, mode="toggle", function="onParam", on=False):
    value = {"id": "value", "defaultValue": "on" if on else "off", "function": function,
             "message": {"type": "virtual", "deviceId": 1, "parameterNumber": ref, "offValue": 0,
                         "onValue": 1}}
    return {"reference": ref, "type": "pad", "mode": mode, "name": name, "color": color,
            "visible": True, "values": [value]}


def scope(ref, color, span, vspan, name="Scope"):
    return {"reference": ref, "type": "custom", "name": name, "color": color, "visible": True,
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


# --- the Sequencer bank: note patterns played by the engine ---

SEQ_DIVISIONS = ["1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32"]
SEQ_NOTES = [36, 36, 48, 36, 39, 36, 43, 46, 36, 36, 48, 36, 41, 39, 43, 34]
SEQ_OFF = (4, 12)
SEQ_HALF = (8, 16)


def step_seq():
    """sixteen steps over three pages: the notes (and the pattern's
    options, the widget), velocity and on, probability and ratchets"""
    grid, labels = [], []
    for i in range(16):
        row, column = divmod(i, 6)
        grid.append((row, column, fader(i + 1, str(i + 1), BLUE, 0, 127, SEQ_NOTES[i],
                                        "fmtNote")))
        velocity = 120 if i % 4 == 0 else 100
        grid.append((row, column, fader(17 + i, "Vel %d" % (i + 1), ORANGE, 0, 127, velocity),
                     2))
        grid.append((3 + row, column, pad(33 + i, "On %d" % (i + 1), ORANGE,
                                          on=(i + 1) not in SEQ_OFF), 2))
        grid.append((row, column, fader(49 + i, "Prob %d" % (i + 1), GREEN, 0, 100,
                                        50 if (i + 1) in SEQ_HALF else 100, "fmtPercent"), 3))
        grid.append((3 + row, column, fader(65 + i, "Ratch %d" % (i + 1), GREEN, 1, 4,
                                            2 if i == 14 else 1), 3))
    grid += [(2, 4, fader(81, "Length", BLUE, 1, 16, 16)),
             (2, 5, choice(82, "Division", BLUE, SEQ_DIVISIONS, SEQ_DIVISIONS.index("1/16"))),
             (3, 0, fader(83, "Swing", BLUE, 0, 75, 0, "fmtPercent")),
             (3, 1, fader(84, "Transpose", BLUE, -24, 24, 0, "fmtSigned")),
             (3, 2, fader(85, "Gate", BLUE, 5, 100, 50, "fmtPercent")),
             (3, 3, fader(86, "Channel", BLUE, 1, 16, 1)),
             (2, 4, fader(87, "Seed", GREEN, 1, 999, 1), 3),
             (4, 0, scope(90, BLUE, 6, 1, "Steps"))]
    labels = [(0, 0, label(100, "Notes", BLUE, 6)), (2, 4, label(101, "Pattern", BLUE, 2)),
              (3, 0, label(102, "Play", BLUE, 4)), (4, 0, label(103, "Steps", BLUE, 6)),
              (0, 0, label(104, "Velocity", ORANGE, 6), 2), (3, 0, label(105, "On", ORANGE, 6), 2),
              (0, 0, label(106, "Probability", GREEN, 6), 3),
              (2, 4, label(107, "Random", GREEN, 2), 3),
              (3, 0, label(108, "Ratchets", GREEN, 6), 3)]
    return {
        "name": "Step Seq", "pages": ["Notes", "Velocity", "Chance"],
        "sources": ["sequencer.lua", "step_seq.lua"],
        "description": "A 16-step note sequencer played by Anton's engine on the transport's "
                       "steps: each step's note, velocity, on, probability and ratchets; the "
                       "pattern's length, division (1/4 to 1/32, triplets), swing, transpose, "
                       "gate, channel and a seed for the probabilities.",
        "devices": [("Controls", 1), ("Notes", 1)],
        "grid": grid, "labels": labels, "header": SEQUENCER_HEADER,
    }


# kick, snare, hat, perc: hits, steps, rotate, note, velocity, probability
DRUM_VOICES = [("Kick", RED, (4, 16, 0, 36, 110, 100)), ("Snare", ORANGE, (2, 16, 4, 38, 100, 100)),
               ("Hat", GREEN, (7, 16, 0, 42, 80, 90)), ("Perc", PURPLE, (3, 8, 2, 39, 90, 75))]


def euclid_drums():
    grid, labels = [], []
    for v, (name, color, (hits, steps_, rotate, note, velocity, prob)) in enumerate(DRUM_VOICES):
        base = v * 6
        grid += [(v, 0, fader(base + 1, "Hits", color, 0, 32, hits)),
                 (v, 1, fader(base + 2, "Steps", color, 1, 32, steps_)),
                 (v, 2, fader(base + 3, "Rotate", color, 0, 31, rotate)),
                 (v, 3, fader(base + 4, "Note", color, 0, 127, note, "fmtNote")),
                 (v, 4, fader(base + 5, "Vel", color, 1, 127, velocity)),
                 (v, 5, fader(base + 6, "Prob", color, 0, 100, prob, "fmtPercent"))]
        labels.append((v, 0, label(50 + v, name, color, 6)))
        grid.append((1, v, pad(29 + v, "Mute " + name, color), 2))
    grid += [(4, 0, scope(40, WHITE, 6, 1, "Rings")),
             (0, 0, choice(25, "Division", WHITE, SEQ_DIVISIONS, SEQ_DIVISIONS.index("1/16")), 2),
             (0, 1, fader(26, "Swing", WHITE, 0, 75, 0, "fmtPercent"), 2),
             (0, 2, fader(27, "Channel", WHITE, 1, 16, 10), 2),
             (0, 3, fader(28, "Seed", WHITE, 1, 999, 1), 2)]
    labels += [(4, 0, label(54, "Rings", WHITE, 6)), (0, 0, label(55, "Pattern", WHITE, 4), 2),
               (1, 0, label(56, "Mute", WHITE, 4), 2)]
    return {
        "name": "Euclid Drums", "pages": ["Rhythm", "Setup"],
        "sources": ["sequencer.lua", "euclid_drums.lua"],
        "description": "Four Euclidean drum voices (kick, snare, hat, perc) played by Anton's "
                       "engine on the transport's steps: each voice's hits spread evenly over "
                       "its steps, rotated, with its note, velocity and probability; the "
                       "division, swing, channel, a seed and a mute for each voice.",
        "devices": [("Controls", 1), ("Notes", 1)],
        "grid": grid, "labels": labels, "header": SEQUENCER_HEADER,
    }


PRESETS = [("Automation", "Basic_LFO", basic_lfo), ("Automation", "Dual_LFO", dual_lfo),
           ("Automation", "Envelope", envelope), ("Automation", "Steps", steps),
           ("Automation", "Random", random_preset),
           ("Sequencer", "Step_Seq", step_seq), ("Sequencer", "Euclid_Drums", euclid_drums)]

SEQUENCER_HEADER = """-- {name}: one of the Sequencer presets shipped with Anton
-- (presets/Sequencer, presets/README.md). Made by tools/make_presets.py from
-- tools/presets/*.lua: edit those, not this.
--
{description}
--
-- Needs Anton's modulation engine (its note patterns); on a unit without it
-- the preset says so and does nothing.
--
-- Copyright (C) 2026 the Anton authors. Free software under the GNU General
-- Public License, version 3 (GPL-3.0-only), as the rest of Anton.
"""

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
    parts = [spec.get("header", HEADER).format(name=spec["name"], description=description),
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
        for entry in entries:
            # (row, column, tile[, page]): 72 slot ids a page
            row, column, tile = entry[:3]
            page = entry[3] if len(entry) > 3 else 1
            tile = dict(tile)
            tile.pop("low", None)
            tile["id"] = tile_id(tile["reference"])
            if tile.get("type") != "label":
                tile["deviceId"] = 1
            tiles.append(tile)
            band = 2 * row + (1 if kind == "control" else 0)
            slot = (page - 1) * 72 + band * 6 + column
            slots.append({"id": slot, "tile": {"id": tile_id(1000 + tile["reference"]),
                                               "slotId": slot, "type": "ref",
                                               "tileId": tile["id"]}})
    every = [entry[2] for entry in spec["grid"]]
    pages = spec.get("pages", [spec.get("page")])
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
            "pages": {str(i + 1): {"id": str(i + 1), "name": name}
                      for i, name in enumerate(pages)},
        }],
        "firstPageId": 1,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    stale = []
    for bank, key, make in PRESETS:
        text = json.dumps(project(key, make()), indent=1, ensure_ascii=False) + "\n"
        path = OUT / bank / (key + ".eproj")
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
