#!/usr/bin/env python3
"""make_presets.py - the banks of presets shipped with Anton
(presets/Automation/*.eproj: modulation sources; presets/Sequencer/*.eproj:
note patterns; presets/MPE/*.eproj: note ids and per-note expression;
presets/README.md) made from their sources: the layouts
here, the Lua in tools/presets/ (common.lua, lfo.lua, sequencer.lua and each
preset's own), written as editor projects (.eproj, schemaVersion 3, an mk2
layout of one page or more and, where a preset has one, an Electra One Mini
layout: 4 x 2 a page and four context buttons, control ids of its own, the
same parameters) with the Lua inside.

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


def fader(ref, name, color, lo, hi, default, formatter=None, function="onParam", param=None):
    value = {"id": "value", "min": lo, "max": hi, "defaultValue": default,
             "message": {"type": "virtual", "deviceId": 1,
                         "parameterNumber": ref if param is None else param, "min": 0,
                         "max": hi - lo}}
    if formatter:
        value["formatter"] = formatter
    if function:
        value["function"] = function
    return {"reference": ref, "type": "fader", "name": name, "color": color, "visible": True,
            "values": [value], "low": lo}


def choice(ref, name, color, items, default, function="onParam", param=None, formatter=None):
    value = {"id": "value", "min": 0, "max": len(items) - 1, "defaultValue": default,
             "function": function,
             "message": {"type": "virtual", "deviceId": 1,
                         "parameterNumber": ref if param is None else param, "min": 0,
                         "max": len(items) - 1},
             "textValues": [{"value": i, "label": label} for i, label in enumerate(items)]}
    if formatter:
        value["formatter"] = formatter
    return {"reference": ref, "type": "list", "name": name, "color": color, "visible": True,
            "values": [value]}


def pad(ref, name, color, mode="toggle", function="onParam", on=False, param=None):
    value = {"id": "value", "defaultValue": "on" if on else "off", "function": function,
             "message": {"type": "virtual", "deviceId": 1,
                         "parameterNumber": ref if param is None else param, "offValue": 0,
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


def again(tile, ref, name=None, **changes):
    """a tile of the mk2 layout again for the Mini's (its own reference, the
    same parameter: the script reads the value either way)"""
    tile = json.loads(json.dumps(tile))
    tile["reference"] = ref
    if name is not None:
        tile["name"] = name
    tile.update(changes)
    return tile


def store(ref, name, values):
    """a hidden Custom control that only holds values (the Mini's: a value
    with no control of its own on a page, e.g. a step's on, kept in the
    preset and its state); values: (id, parameter, lo, hi, default)"""
    return {"reference": ref, "type": "custom", "name": name, "color": WHITE, "visible": False,
            "values": [{"id": vid, "min": lo, "max": hi, "defaultValue": default,
                        "function": "onParam",
                        "message": {"type": "virtual", "deviceId": 1, "parameterNumber": number,
                                    "min": 0, "max": hi - lo}}
                       for vid, number, lo, hi, default in values]}


def button(ref, name, color, param, mode="momentary", function="onButton"):
    """a pad on one of the Mini's context buttons: pressed as any pad (its
    value function), pushed (the script's switch callback)"""
    return pad(ref, name, color, mode=mode, function=function, param=param)


def mini_buttons(first, pages, left, right=None):
    """each page's context buttons: left (one or two tiles' makers, taking
    the page) and Prev, Next; references from first, four a page"""
    out = []
    for page in range(1, pages + 1):
        ref = first + 4 * (page - 1)
        for column, make in enumerate(left):
            if make is not None:
                tile = make(page, ref + column)
                if tile is not None:
                    out.append((page, "button", column, tile))
        out.append((page, "button", 2, button(ref + 2, "Prev", BLUE, PREV)))
        out.append((page, "button", 3, button(ref + 3, "Next", BLUE, NEXT)))
    return out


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


def lfo_mini(mk2, base, page, color, name, scope_ref):
    """an LFO's two Mini pages from page: Shape, Rate, Sync, Division; Depth,
    Offset and a scope over two cells; then Phase, Width, Retrig (its CC
    output's hidden control beside them); Send CC, CC Num, CC Ch"""
    grid = [(page, k // 4, k % 4, again(mk2[base + k + 1], 200 + base + k + 1))
            for k in range(6)]
    grid.append((page, 1, 2, scope(scope_ref, color, 2, 0)))
    grid += [(page + 1, 0, k, again(mk2[base + 7 + k], 207 + base + k)) for k in range(3)]
    grid.append((page + 1, 0, 3, again(mk2[base + 13], 213 + base)))
    grid += [(page + 1, 1, k, again(mk2[base + 10 + k], 210 + base + k)) for k in range(3)]
    return grid


def lfo_mini_labels(page, color, name, first):
    return [(page, 0, 0, label(first, name, color, 4)),
            (page, 1, 0, label(first + 1, "Level", color, 2)),
            (page, 1, 2, label(first + 2, "Scope", color, 2)),
            (page + 1, 0, 0, label(first + 3, "Shape", color, 3)),
            (page + 1, 1, 0, label(first + 4, "MIDI CC", WHITE, 3))]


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
        "name": "Basic LFO", "page": "LFO", "sources": ["mini.lua", "lfo.lua", "basic_lfo.lua", "lfo_main.lua"],
        "description": "An LFO on the lane \"LFO\" (-1..1): seven shapes, a rate in Hz or synced "
                       "to the transport, depth, offset, phase, pulse width, a restart on each "
                       "note, and an optional MIDI CC output.",
        "devices": [("Controls", 1), ("CC Out", 1)],
        "grid": grid, "labels": labels,
        "mini": {"pages": ["LFO", "More"],
                 "grid": lfo_mini(tiles_of(grid), 0, 1, BLUE, "LFO", 240)
                 + mini_buttons(300, 2, []),
                 "labels": lfo_mini_labels(1, BLUE, "LFO", 250)},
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
        "sources": ["mini.lua", "lfo.lua", "dual_lfo.lua", "lfo_main.lua"],
        "description": "Two independent LFOs on the lanes \"LFO 1\" and \"LFO 2\" (-1..1), each "
                       "with the controls of Basic LFO and its own MIDI CC output.",
        "devices": [("Controls", 1), ("CC Out 1", 1), ("CC Out 2", 1)],
        "grid": grid, "labels": labels,
        "mini": {"pages": ["LFO 1", "LFO 1 More", "LFO 2", "LFO 2 More"],
                 "grid": lfo_mini(tiles_of(grid), 0, 1, BLUE, "LFO 1", 240)
                 + lfo_mini(tiles_of(grid), 20, 3, ORANGE, "LFO 2", 241)
                 + mini_buttons(300, 4, []),
                 "labels": lfo_mini_labels(1, BLUE, "LFO 1", 250)
                 + lfo_mini_labels(3, ORANGE, "LFO 2", 260)},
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
        "name": "Envelope", "page": "Envelope", "sources": ["mini.lua", "envelope.lua"],
        "description": "An ADSR envelope on the lane \"Env\" (0..1), triggered by the notes "
                       "into the preset (any channel or one), with a velocity amount, legato (no "
                       "new attack while a note is held), a manual trigger and an optional MIDI "
                       "CC output.",
        "devices": [("Controls", 1), ("CC Out", 1)],
        "grid": grid, "labels": labels,
        "mini": envelope_mini(tiles_of(grid)),
    }


def envelope_mini(mk2):
    """the Mini's two pages: Attack, Decay, Sustain, Release and the scope
    across the row; Velocity, Channel, Legato (the CC output's hidden
    control beside them), Send CC, CC Num, CC Ch; the button Trigger (held:
    the attack to the sustain, let go: the release), Prev, Next"""
    grid = [(1, 0, k, again(mk2[k + 1], 201 + k)) for k in range(4)]
    grid.append((1, 1, 0, scope(240, GREEN, 4, 0)))
    grid += [(2, 0, 0, again(mk2[5], 205)), (2, 0, 1, again(mk2[6], 206)),
             (2, 0, 2, again(mk2[11], 211)), (2, 0, 3, again(mk2[13], 213))]
    grid += [(2, 1, k, again(mk2[8 + k], 208 + k)) for k in range(3)]
    grid += mini_buttons(300, 2, [lambda page, ref: button(ref, "Trigger", GREEN, 7,
                                                           function="onTrigger")])
    labels = [(1, 0, 0, label(250, "ADSR", GREEN, 4)), (1, 1, 0, label(251, "Scope", GREEN, 4)),
              (2, 0, 0, label(252, "Notes", GREEN, 3)), (2, 1, 0, label(253, "MIDI CC", WHITE, 3))]
    return {"pages": ["Envelope", "Notes"], "grid": grid, "labels": labels}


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
        "name": "Steps", "page": "Steps", "sources": ["mini.lua", "steps.lua"],
        "description": "A step sequence of up to 16 steps on the lane \"Steps\" (0..1), synced "
                       "to the transport, with its length, the step's division, glide and an "
                       "optional MIDI CC output.",
        "devices": [("Controls", 1), ("CC Out", 1)],
        "grid": grid, "labels": labels,
        "mini": steps_mini(tiles_of(grid)),
    }


def steps_mini(mk2):
    """the Mini's four pages: Steps 1-8, Steps 9-16, Pattern (Length,
    Division, Glide, the CC output's hidden control; the scope across the
    row), MIDI CC (Send CC, CC Num, CC Ch); the buttons Prev, Next"""
    grid = []
    for i in range(16):
        page, k = divmod(i, 8)
        grid.append((1 + page, k // 4, k % 4, again(mk2[i + 1], 201 + i)))
    grid += [(3, 0, k, again(mk2[17 + k], 217 + k)) for k in range(3)]
    grid += [(3, 0, 3, again(mk2[23], 223)), (3, 1, 0, scope(240, PURPLE, 4, 0))]
    grid += [(4, 0, k, again(mk2[20 + k], 220 + k)) for k in range(3)]
    grid += mini_buttons(300, 4, [])
    labels = [(3, 0, 0, label(250, "Pattern", PURPLE, 3)), (3, 1, 0, label(251, "Scope", PURPLE, 4)),
              (4, 0, 0, label(252, "MIDI CC", WHITE, 3))]
    return {"pages": ["Steps 1-8", "Steps 9-16", "Pattern", "MIDI CC"], "grid": grid,
            "labels": labels}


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
        "name": "Random", "page": "Random", "sources": ["mini.lua", "lfo.lua", "random.lua", "lfo_main.lua"],
        "description": "Random values on the lane \"Random\" (-1..1): sample and hold, smoothed "
                       "as far as asked, free or synced, a seed (the same seed, the same "
                       "sequence), a restart on each note, and an optional MIDI CC output.",
        "devices": [("Controls", 1), ("CC Out", 1)],
        "grid": grid, "labels": labels,
        "mini": random_mini(tiles_of(grid)),
    }


def random_mini(mk2):
    """the Mini's two pages: Rate, Sync, Division, Smooth; Depth, Offset and
    the scope over two cells; Seed, Retrig (the CC output's hidden control
    beside them), Send CC, CC Num, CC Ch; the buttons Prev, Next"""
    grid = [(1, k // 4, k % 4, again(mk2[k + 1], 201 + k)) for k in range(6)]
    grid.append((1, 1, 2, scope(240, RED, 2, 0)))
    grid += [(2, 0, 0, again(mk2[7], 207)), (2, 0, 1, again(mk2[8], 208)),
             (2, 0, 3, again(mk2[13], 213))]
    grid += [(2, 1, k, again(mk2[10 + k], 210 + k)) for k in range(3)]
    grid += mini_buttons(300, 2, [])
    labels = [(1, 0, 0, label(250, "Random", RED, 4)), (1, 1, 0, label(251, "Level", RED, 2)),
              (1, 1, 2, label(252, "Scope", RED, 2)), (2, 0, 0, label(253, "Sequence", RED, 2)),
              (2, 1, 0, label(254, "MIDI CC", WHITE, 3))]
    return {"pages": ["Random", "More"], "grid": grid, "labels": labels}


# --- the Sequencer bank: note patterns played by the engine ---

SEQ_DIVISIONS = ["1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32"]

# the Mini layouts' own parameters: the step selected (Step Seq's Chance
# page) and its probability and ratchets; the context buttons (momentary)
STEP_SEL, PROB_SEL, RATCH_SEL = 110, 111, 112
RANDOM, CLEAR, PREV, NEXT = 120, 121, 126, 127
DARK = "5A5A5A"

# Step Seq's step details: each step's own gate (0: the pattern's Gate,
# 1-100 %; 128 added when the step is tied) and micro timing (-50..50 % of
# a step), held by hidden controls (a step i: base + i); the detail page's
# controls (its parameters; the mk2's references) and its page
SGATE, MICRO = 130, 150
DNOTE, DVEL, DGATE, DPROB, DRATCH, DMICRO, DTIE, MULTI, CLOSE, DSTEP = range(190, 200)


# the Steps pages' pads: momentary, a parameter each (step i: STEPPAD + i),
# their value function sees the press and the letting go
STEPPAD = 170


def tiles_of(grid):
    return {entry[2]["reference"]: entry[2] for entry in grid}


def later(entries, pages):
    """mk2 grid entries (row, column, tile[, page]) moved pages on"""
    return [(row, column, tile, (rest[0] if rest else 1) + pages)
            for row, column, tile, *rest in entries]


def step_pad(ref, i):
    """step i's pad on a Steps page (a tap toggles it, held it opens the
    detail page; its colour the step's state: tools/presets/step_seq.lua)"""
    return pad(ref, str(i), ORANGE, mode="momentary", function="onStepPad", param=STEPPAD + i)
SEQ_NOTES = [36, 36, 48, 36, 39, 36, 43, 46, 36, 36, 48, 36, 41, 39, 43, 34]
SEQ_OFF = (4, 12)
SEQ_HALF = (8, 16)


def step_details(ref, name=True):
    """the detail page's controls (Step Seq's step details): Note, Velocity,
    Gate, Probability, Ratchet, Micro, Tie and Step, references from ref
    (+ 0..6, 9), their parameters 190-196 and 199; the mk2's names whole,
    the Mini's short"""
    def r(param):
        return ref + param - DNOTE
    return [fader(r(DNOTE), "Note", BLUE, 0, 127, 60, "fmtDNote", "onDetail", param=DNOTE),
            fader(r(DVEL), "Velocity" if name else "Vel", ORANGE, 0, 127, 100, "fmtDVel",
                  "onDetail", param=DVEL),
            fader(r(DGATE), "Gate", BLUE, 0, 100, 0, "fmtDGate", "onDetail", param=DGATE),
            fader(r(DPROB), "Probability" if name else "Prob", GREEN, 0, 100, 100, "fmtDProb",
                  "onDetail", param=DPROB),
            fader(r(DRATCH), "Ratchet" if name else "Ratch", GREEN, 1, 4, 1, "fmtDRatch",
                  "onDetail", param=DRATCH),
            fader(r(DMICRO), "Micro", BLUE, -50, 50, 0, "fmtDMicro", "onDetail", param=DMICRO),
            choice(r(DTIE), "Tie", BLUE, ["Off", "On"], 0, function="onDetail", param=DTIE,
                   formatter="fmtDTie"),
            fader(r(DSTEP), "Step", GREEN, 1, 16, 1, "fmtDStep", "onDetailStep", param=DSTEP)]


def step_stores(gates_ref, micro_ref):
    """the hidden controls of the steps' own gates (and ties) and micro
    timing, sixteen values each"""
    return (store(gates_ref, "Gates", [("gate%d" % (i + 1), SGATE + i + 1, 0, 228, 0)
                                       for i in range(16)]),
            store(micro_ref, "Micro", [("micro%d" % (i + 1), MICRO + i + 1, -50, 50, 0)
                                       for i in range(16)]))


def step_seq():
    """sixteen steps over four pages: the steps' pads (a tap toggles a step,
    held it opens the detail; a pad controller's pads), the notes (and the
    pattern's options, the widget), velocity and on, probability and
    ratchets; a detail page (Step: a step's or the selected steps' details,
    shown over the current page on a long press on a pad or the widget)"""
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
             (3, 1, fader(84, "Transpose", BLUE, -24, 24, 0, "fmtSemitones")),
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
    # the steps' own gates and micro timing: hidden, on Chance's empty cells
    gates, micro = step_stores(95, 96)
    grid += [(2, 5, gates, 3), (5, 4, micro, 3)]
    # the detail page (4 here, 5 once Steps is put first): the widget again
    # in row 4, so the panel holds it (a touch on it is the panel's; on
    # Notes the panel covers the page's widget); its controls in rows 5 and
    # 6 (control set 3), Multi and Close. On Steps the panel leaves the pads
    # (rows 1-3) uncovered
    details = step_details(DNOTE)
    grid += [(4, c, t, 4) for c, t in enumerate(details[:6])]
    grid += [(5, 0, details[6], 4), (5, 1, details[7], 4),
             (5, 4, pad(MULTI, "Multi", GREEN, function="onMulti"), 4),
             (5, 5, pad(CLOSE, "Close", WHITE, mode="momentary", function="onClose"), 4),
             (3, 0, scope(99, BLUE, 6, 0, "Steps"), 4)]
    labels += [(3, 0, label(98, "Steps", BLUE, 6), 4), (4, 0, label(97, "Step", GREEN, 6), 4)]
    # the page Steps first: a pad a step (rows 1-3, six a row), Length and
    # Division after them, the widget under them (rows 4-6)
    grid, labels = later(grid, 1), later(labels, 1)
    for i in range(16):
        row, column = divmod(i, 6)
        grid.append((row, column, step_pad(STEPPAD + 1 + i, i + 1)))
    grid += [(2, 4, again(tiles_of(grid)[81], 188, "Length")),
             (2, 5, again(tiles_of(grid)[82], 189, "Division")),
             (3, 0, scope(91, BLUE, 6, 2, "Steps"))]
    labels += [(0, 0, label(109, "Steps", ORANGE, 6)), (2, 4, label(110, "Pattern", BLUE, 2)),
               (3, 0, label(111, "Notes", BLUE, 6))]
    return {
        "name": "Step Seq", "pages": ["Steps", "Notes", "Velocity", "Chance", "Step"],
        "detail": ["Step"],
        "sources": ["mini.lua", "sequencer.lua", "step_seq.lua"],
        "description": "A 16-step note sequencer played by Anton's engine on the transport's "
                       "steps: each step's note, velocity, on, probability and ratchets; the "
                       "pattern's length, division (1/4 to 1/32, triplets), swing, transpose, "
                       "gate, channel and a seed for the probabilities.",
        "devices": [("Controls", 1), ("Notes", 1)],
        "grid": grid, "labels": labels, "header": SEQUENCER_HEADER,
        "mini": step_seq_mini(tiles_of(grid)),
    }


def step_seq_mini(mk2):
    """the Mini's eight pages: the steps' pads eight a page, the notes and
    the velocities eight a page (a push on a knob or pad turns its step on
    or off), Chance (the widget, the step selected and its probability and
    ratchets, the seed), Setup (and Random); the buttons Multi, Clear, Prev,
    Next. The steps' on (the mk2's pads), probabilities and ratchets are the
    values of three hidden controls"""
    grid = []
    for i in range(16):
        page, k = divmod(i, 8)
        row, column = divmod(k, 4)
        grid.append((1 + page, row, column, again(mk2[i + 1], 201 + i)))
        grid.append((3 + page, row, column, again(mk2[17 + i], 217 + i)))
    grid += [(5, 0, 0, scope(290, BLUE, 4, 0, "Steps")),
             (5, 1, 0, fader(288, "Step", GREEN, 1, 16, 1, function="onSelect", param=STEP_SEL)),
             (5, 1, 1, fader(289, "Prob", GREEN, 0, 100, 100, "fmtPercent", "onSelected",
                             param=PROB_SEL)),
             (5, 1, 2, fader(293, "Ratch", GREEN, 1, 4, 1, function="onSelected",
                             param=RATCH_SEL)),
             (5, 1, 3, again(mk2[87], 287))]
    # the values with no knob of their own: hidden, under the widget and on
    # Setup's empty cell
    grid += [(5, 0, 1, store(291, "Probability", [("prob%d" % (i + 1), 49 + i, 0, 100,
                                                     mk2[49 + i]["values"][0]["defaultValue"])
                                                    for i in range(16)])),
             (5, 0, 2, store(292, "Ratchets", [("ratch%d" % (i + 1), 65 + i, 1, 4,
                                                 mk2[65 + i]["values"][0]["defaultValue"])
                                                for i in range(16)]))]
    for c, ref in enumerate((81, 82, 83, 84, 85, 86)):
        grid.append((6, c // 4, c % 4, again(mk2[ref], 200 + ref)))
    # Random (new notes): a pad on Setup, over the hidden On
    grid.append((6, 1, 2, pad(297, "Random", WHITE, mode="momentary", function="onButton",
                              param=RANDOM)))
    grid.append((6, 1, 2, store(294, "On", [("on%d" % (i + 1), 33 + i, 0, 1,
                                              0 if (i + 1) in SEQ_OFF else 1)
                                             for i in range(16)])))
    # the steps' own gates and micro timing: hidden, under the widget and on
    # Setup's last cell
    gates, micro = step_stores(295, 296)
    grid += [(5, 0, 3, gates), (6, 1, 3, micro)]
    # the detail page (7 here, 9 once the Steps pages are put first): Note,
    # Vel, Gate, Prob; Ratch, Micro, Tie, Step; the buttons Multi and Close
    details = step_details(390, name=False)
    grid += [(7, k // 4, k % 4, t) for k, t in enumerate(details)]
    grid += [(7, "button", 0, button(332, "Multi", GREEN, MULTI, mode="toggle",
                                     function="onMulti")),
             (7, "button", 1, button(333, "Close", WHITE, CLOSE, function="onClose"))]
    labels = [(5, 0, 0, label(400, "Steps", BLUE, 4)), (5, 1, 0, label(401, "Step", GREEN, 3)),
              (5, 1, 3, label(402, "Random", GREEN, 1)), (6, 0, 0, label(403, "Pattern", BLUE, 4)),
              (6, 1, 0, label(404, "Play", BLUE, 2)), (7, 0, 0, label(405, "Step", GREEN, 4)),
              (7, 1, 0, label(406, "Timing", BLUE, 4))]
    # the pages Steps 1-8 and 9-16 first: a pad a step, two rows of four
    # (zynthian: a row of eight pads each on an 8 x 8 pad grid)
    grid = [(page + 2, *rest) for page, *rest in grid]
    labels = [(page + 2, *rest) for page, *rest in labels]
    for i in range(16):
        page, k = divmod(i, 8)
        grid.append((1 + page, k // 4, k % 4, step_pad(STEPPAD + 301 + i, i + 1)))
        if k == 0:
            labels.append((1 + page, 0, 0, label(407 + page, "Steps", ORANGE, 4)))
    # the buttons: Multi (the detail page's Multi too: one parameter; on, taps
    # pick steps), Clear (the picked ones, else all), Prev, Next
    grid += mini_buttons(300, 8, [lambda page, ref: button(ref, "Multi", GREEN, MULTI,
                                                           mode="toggle", function="onMulti"),
                                  lambda page, ref: button(ref, "Clear", RED, CLEAR)])
    return {"pages": ["Steps 1-8", "Steps 9-16", "Notes 1-8", "Notes 9-16", "Vel 1-8",
                      "Vel 9-16", "Chance", "Setup", "Step"], "detail": ["Step"],
            "grid": grid, "labels": labels}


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
        "sources": ["mini.lua", "sequencer.lua", "euclid_drums.lua"],
        "description": "Four Euclidean drum voices (kick, snare, hat, perc) played by Anton's "
                       "engine on the transport's steps: each voice's hits spread evenly over "
                       "its steps, rotated, with its note, velocity and probability; the "
                       "division, swing, channel, a seed and a mute for each voice.",
        "devices": [("Controls", 1), ("Notes", 1)],
        "grid": grid, "labels": labels, "header": SEQUENCER_HEADER,
        "mini": euclid_drums_mini(tiles_of(grid)),
    }


def euclid_drums_mini(mk2):
    """the Mini's five pages: a voice a page (Hits, Steps, Rotate, Note; Vel,
    Prob and its ring; a push on a knob mutes the voice, as its Mute
    button), Setup (Division, Swing, Channel, Seed; the four rings); the
    buttons Mute (a voice's page), Prev, Next"""
    grid, labels = [], []
    for v, (name, color, _) in enumerate(DRUM_VOICES):
        base = v * 6
        for k in range(6):
            grid.append((1 + v, k // 4, k % 4, again(mk2[base + k + 1], 200 + base + k + 1)))
        ring = scope(241 + v, color, 2, 0, "Ring")
        grid.append((1 + v, 1, 2, ring))
        labels.append((1 + v, 0, 0, label(250 + v, name, color, 4)))
    for c, ref in enumerate((25, 26, 27, 28)):
        grid.append((5, 0, c, again(mk2[ref], 200 + ref)))
    grid.append((5, 1, 0, scope(245, WHITE, 4, 0, "Rings")))
    labels += [(5, 0, 0, label(254, "Pattern", WHITE, 4)), (5, 1, 0, label(255, "Rings", WHITE, 4))]

    def mute(page, ref):
        if page > 4:
            return None
        name, color, _ = DRUM_VOICES[page - 1]
        return button(ref, "Mute", color, 28 + page, mode="toggle", function="onParam")
    grid += mini_buttons(300, 5, [mute])
    return {"pages": [v[0] for v in DRUM_VOICES] + ["Setup"], "grid": grid, "labels": labels}


# --- the MPE bank: note ids and per-note expression (docs/mpe-plan.md A7) ---

MPE_DIVISIONS = ["1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32"]


def mpe_monitor():
    grid = [(0, 0, scope(40, WHITE, 6, 3, "Notes")),
            (4, 0, pad(1, "Thru", GREEN)),
            (4, 1, fader(2, "Bend range", BLUE, 1, 48, 48, "fmtSemitones"))]
    labels = [(0, 0, label(50, "Notes in: id, pressure, pitch, timbre", WHITE, 6)),
              (4, 0, label(51, "Monitor", WHITE, 6))]
    return {
        "name": "MPE Monitor", "page": "Monitor",
        "sources": ["mpe.lua", "mpe_monitor.lua"],
        "description": "The notes that come in on Port 1, each with its note id (Anton's), and "
                       "the expressions that reach each one: pressure (from poly pressure or "
                       "an MPE member channel), pitch and timbre (an MPE member channel's bend "
                       "and CC 74). Thru plays them on to Port 1, each made from the note it "
                       "plays, its expressions after it.",
        "devices": [("Controls", 1), ("Notes", 1)],
        "grid": grid, "labels": labels, "header": MPE_HEADER,
    }


def expressive_steps():
    grid = [(0, 0, scope(40, ORANGE, 6, 3, "Steps")),
            (4, 0, fader(1, "Root", ORANGE, 24, 96, 48, "fmtNote")),
            (4, 1, choice(2, "Division", ORANGE, MPE_DIVISIONS, MPE_DIVISIONS.index("1/8"))),
            (4, 2, fader(3, "Channel", ORANGE, 1, 16, 1)),
            (5, 0, fader(4, "Swell", ORANGE, 0, 100, 80, "fmtPercent")),
            (5, 1, fader(5, "Glide", BLUE, -12, 12, 2, "fmtSemitones")),
            (5, 2, fader(6, "Wobble", PURPLE, 0, 100, 30, "fmtPercent")),
            (5, 3, fader(7, "Rate", PURPLE, 0, 100, 60, "fmtWobbleRate"))]
    labels = [(0, 0, label(50, "Steps", ORANGE, 6)), (4, 0, label(51, "Pattern", ORANGE, 6)),
              (5, 0, label(52, "Expression", BLUE, 6))]
    return {
        "name": "Expressive Steps", "page": "Steps",
        "sources": ["mpe.lua", "expressive_steps.lua"],
        "description": "Eight steps played by Anton's engine on the transport, each note with "
                       "its own expression: a pressure swell over the note (Swell), a pitch "
                       "glide of every second note (Glide, semitones) and the timbre of every "
                       "note moved by an LFO (Wobble, Rate). Pressure goes out as poly "
                       "pressure; pitch and timbre need a host that takes per-note expression "
                       "(zynthian's note ring, MPE).",
        "devices": [("Controls", 1), ("Notes", 1)],
        "grid": grid, "labels": labels, "header": MPE_HEADER,
    }


def mpe_arp():
    grid = [(0, 0, scope(40, GREEN, 6, 3, "Arp")),
            (4, 0, fader(1, "Rate", GREEN, 1, 32, 8, "fmtSteps")),
            (4, 1, fader(2, "Gate", GREEN, 5, 100, 50, "fmtPercent")),
            (4, 2, choice(3, "Mode", GREEN, ["Up", "Down", "Order"], 0)),
            (4, 3, fader(4, "Octaves", GREEN, 1, 4, 1)),
            (4, 4, fader(5, "Channel", GREEN, 1, 16, 1))]
    labels = [(0, 0, label(50, "Held notes, arpeggiated", GREEN, 6)),
              (4, 0, label(51, "Arp", GREEN, 6))]
    return {
        "name": "MPE Arp", "page": "Arp",
        "sources": ["mpe.lua", "mpe_arp.lua"],
        "description": "The notes held on Port 1, arpeggiated by Anton's engine (up, down or "
                       "as pressed, over 1-4 octaves, Rate steps a second from the first note "
                       "held). Each note of the arp is made from the held note it plays (its "
                       "parent, during the parent's life), and the held note's pitch, pressure "
                       "and timbre follow onto it while it sounds, at the held note's frames "
                       "(the host's audio thread). Only the arp's notes go on: the unit's thru "
                       "forwards none of the held ones (Anton's midi.thru).",
        "devices": [("Controls", 1), ("Notes", 1)],
        "grid": grid, "labels": labels, "header": MPE_HEADER,
    }


def echo():
    grid = [(0, 0, scope(40, PURPLE, 6, 3, "Echo")),
            (4, 0, fader(1, "Time", PURPLE, 50, 2000, 250)),
            (4, 1, fader(2, "Repeats", PURPLE, 1, 4, 3)),
            (4, 2, fader(3, "Feedback", PURPLE, 10, 100, 70, "fmtPercent")),
            (4, 3, fader(4, "Channel", PURPLE, 1, 16, 1))]
    labels = [(0, 0, label(50, "Echoes of each note", PURPLE, 6)),
              (4, 0, label(51, "Echo", PURPLE, 6))]
    return {
        "name": "Echo", "page": "Echo",
        "sources": ["mpe.lua", "echo.lua"],
        "description": "Each note on Port 1 plays at once and again 1-4 times, Time ms apart, "
                       "each echo softer by Feedback. Each echo is made from the note it echoes "
                       "from that note's start (replay): the note's expressions (pressure, "
                       "pitch) are replayed onto every echo, shifted to its start. The note "
                       "goes on once, as Echo's: the unit's thru forwards none of the input's "
                       "notes (Anton's midi.thru).",
        "devices": [("Controls", 1), ("Notes", 1)],
        "grid": grid, "labels": labels, "header": MPE_HEADER,
    }


def per_note_envelope():
    grid = [(0, 0, scope(40, ORANGE, 6, 3, "Voices")),
            (4, 0, fader(1, "Attack", ORANGE, 0, 1000, 400, "fmtTime")),
            (4, 1, fader(2, "Decay", ORANGE, 0, 1000, 650, "fmtTime")),
            (4, 2, fader(3, "Sustain", ORANGE, 0, 100, 60, "fmtPercent")),
            (4, 3, fader(4, "Release", ORANGE, 0, 1000, 700, "fmtTime")),
            (4, 4, fader(5, "Velocity", ORANGE, 0, 100, 50, "fmtPercent")),
            (4, 5, choice(6, "Follow", GREEN, ["Thru", "Played"], 0)),
            (5, 0, choice(7, "Target", BLUE, ["Timbre", "Pressure", "Pitch"], 0)),
            (5, 1, fader(8, "Range", BLUE, -24, 24, 12, "fmtSemitones")),
            (5, 3, choice(9, "LFO", PURPLE, ["Off", "Timbre", "Pressure", "Pitch"], 0)),
            (5, 4, fader(10, "LFO Rate", PURPLE, 0, 1000, 800, "fmtRate")),
            (5, 5, fader(11, "LFO Depth", PURPLE, 0, 100, 30, "fmtPercent"))]
    labels = [(0, 0, label(50, "Each note's own envelope", ORANGE, 6)),
              (4, 0, label(51, "Envelope", ORANGE, 5)), (4, 5, label(52, "Notes", GREEN, 1)),
              (5, 0, label(53, "Target", BLUE, 2)), (5, 3, label(54, "Per-note LFO", PURPLE, 3))]
    return {
        "name": "Per-Note Envelope", "page": "Envelope",
        "sources": ["mini.lua", "mpe.lua", "per_note_envelope.lua"],
        "description": "An ADSR envelope of each note's own, sent as that note's expression: "
                       "its timbre, pressure or pitch (Range semitones at the peak), the note's "
                       "velocity scaling its peak (Velocity), with an optional per-note LFO on "
                       "another expression (its phase from each note's start). On an output "
                       "encoded MPE each note's values go to its member channel (CC 74, channel "
                       "pressure, bend): overlapping notes, of one key too, each with its own "
                       "curve. Follow: Thru follows the notes on Port 1 as the unit's thru plays "
                       "them on (keyboard -> Anton -> MPE synth), Played plays each note itself "
                       "(made from the note it plays) and follows the notes it sends.",
        "devices": [("Controls", 1), ("Notes", 1)],
        "grid": grid, "labels": labels, "header": PER_NOTE_HEADER,
        "mini": per_note_envelope_mini(tiles_of(grid)),
    }


def per_note_envelope_mini(mk2):
    """the Mini's two pages: Attack, Decay, Sustain, Release and the voices
    across the row; Velocity, Follow, Target, Range; LFO, LFO Rate, LFO
    Depth; the buttons Prev, Next"""
    grid = [(1, 0, k, again(mk2[k + 1], 201 + k)) for k in range(4)]
    grid.append((1, 1, 0, scope(240, ORANGE, 4, 0, "Voices")))
    grid += [(2, 0, k, again(mk2[5 + k], 205 + k)) for k in range(4)]
    grid += [(2, 1, k, again(mk2[9 + k], 209 + k)) for k in range(3)]
    grid += mini_buttons(300, 2, [])
    labels = [(1, 0, 0, label(250, "Envelope", ORANGE, 4)), (1, 1, 0, label(251, "Voices", ORANGE, 4)),
              (2, 0, 0, label(252, "Target", BLUE, 4)), (2, 1, 0, label(253, "Per-note LFO", PURPLE, 3))]
    return {"pages": ["Envelope", "Target"], "grid": grid, "labels": labels}


PRESETS = [("Automation", "Basic_LFO", basic_lfo), ("Automation", "Dual_LFO", dual_lfo),
           ("Automation", "Envelope", envelope), ("Automation", "Steps", steps),
           ("Automation", "Random", random_preset),
           ("Sequencer", "Step_Seq", step_seq), ("Sequencer", "Euclid_Drums", euclid_drums),
           ("MPE", "MPE_Monitor", mpe_monitor), ("MPE", "Expressive_Steps", expressive_steps),
           ("MPE", "MPE_Arp", mpe_arp), ("MPE", "Echo", echo),
           ("MPE", "Per_Note_Envelope", per_note_envelope)]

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

MPE_HEADER = """-- {name}: one of the MPE presets shipped with Anton (presets/MPE,
-- presets/README.md). Made by tools/make_presets.py from tools/presets/*.lua:
-- edit those, not this.
--
{description}
--
-- Needs Anton's note ids (API 22: midi.sendExpression, midi.parent); on a
-- unit, or an older Anton, the preset says so and does nothing.
--
-- Copyright (C) 2026 the Anton authors. Free software under the GNU General
-- Public License, version 3 (GPL-3.0-only), as the rest of Anton.
"""

PER_NOTE_HEADER = """-- {name}: one of the MPE presets shipped with Anton (presets/MPE,
-- presets/README.md). Made by tools/make_presets.py from tools/presets/*.lua:
-- edit those, not this.
--
{description}
--
-- Needs Anton's per-note modulation (API 26: modulation.envelope with
-- perNote = true); on a unit, or an older Anton, the preset says so and
-- does nothing.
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
    # the parameters whose range does not start at 0, either layout's
    low = {}
    for tile in tiles:
        for value in tile.get("values", []):
            message = value.get("message", {})
            if message.get("type") == "virtual" and value.get("min"):
                low[message["parameterNumber"]] = value["min"]
    description = "\n".join("-- " + line for line in textwrap.wrap(spec["description"], 76))
    parts = [spec.get("header", HEADER).format(name=spec["name"], description=description),
             "local LOW = { " + ", ".join("[%d] = %d" % kv for kv in sorted(low.items()))
             + " } -- the controls whose range does not start at 0\n"]
    for name in ["common.lua"] + spec["sources"]:
        parts.append((SOURCES / name).read_text(encoding="utf-8"))
    return "\n".join(parts)


def mk2_slot(entry, kind):
    """(row, column, tile[, page]): 72 slot ids a page, a band of labels
    above each row"""
    row, column, tile = entry[:3]
    page = entry[3] if len(entry) > 3 else 1
    band = 2 * row + (1 if kind == "control" else 0)
    return (page - 1) * 72 + band * 6 + column, tile


def mini_slot(entry, kind):
    """(page, row, column, tile), row 0 or 1, or "button" (a context
    button); a label's row the band above it (2: above the buttons): 24 slot
    ids a page in 6 bands of 4"""
    page, row, column, tile = entry
    if row == "button":
        band = 5
    else:
        band = 2 * row + (1 if kind == "control" else 0)
    return (page - 1) * 24 + band * 4 + column, tile


def project(key, spec):
    def tile_id(ref):
        return str(uuid.uuid5(NAMESPACE, "%s/%d" % (key, ref)))

    tiles = []

    def slots_of(grid, labels, place):
        slots = []
        for kind, entries in (("control", grid), ("label", labels)):
            for entry in entries:
                slot, tile = place(entry, kind)
                tile = dict(tile)
                tile.pop("low", None)
                tile["id"] = tile_id(tile["reference"])
                if tile.get("type") != "label":
                    tile["deviceId"] = 1
                tiles.append(tile)
                slots.append({"id": slot, "tile": {"id": tile_id(1000 + tile["reference"]),
                                                   "slotId": slot, "type": "ref",
                                                   "tileId": tile["id"]}})
        return sorted(slots, key=lambda s: s["id"])

    def pages_of(names, detail=()):
        pages = {str(i + 1): {"id": str(i + 1), "name": name} for i, name in enumerate(names)}
        for page in pages.values():
            if page["name"] in detail:
                # a detail page: shown over the current page (pages.showDetail),
                # left out of the page navigation
                page["detail"] = True
        return pages

    layouts = [{
        "id": "mk2-6x6", "targetDevice": "mk2", "name": "6x6",
        "slots": slots_of(spec["grid"], spec["labels"], mk2_slot),
        "pages": pages_of(spec.get("pages", [spec.get("page")]), spec.get("detail", ())),
    }]
    mini = spec.get("mini")
    if mini:
        layouts.append({
            "id": "mini-4x2", "targetDevice": "mini", "name": "4x2",
            "slots": slots_of(mini["grid"], mini["labels"], mini_slot),
            "pages": pages_of(mini["pages"], mini.get("detail", ())),
        })
    refs = [t["reference"] for t in tiles]
    if len(refs) != len(set(refs)):
        raise SystemExit("%s: a reference used twice: %s"
                         % (key, sorted(r for r in set(refs) if refs.count(r) > 1)))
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
        "lua": lua_for(spec, tiles),
        "routerLua": "",
        "devices": devices,
        "tiles": sorted(tiles, key=lambda t: t["reference"]),
        "categories": [],
        "layouts": layouts,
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
