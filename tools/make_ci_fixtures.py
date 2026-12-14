#!/usr/bin/env python3
"""make_ci_fixtures.py - the presets of our own that stand in for the
community presets in CI (data/ is never published, so CI has none):

  tests/fixtures/stepgrid/stepgrid.epr   STEP GRID: a Lua widget step grid
      (PATTERNS: paint, touch and knob callbacks), QUICK MODE and RUN
      widgets, channel rings, modulation cards, a pattern memory; four
      pages; four Euclidean-style channels played on the MIDI clock (or its
      own clock); a pattern bank persisted with persist()/recall(). The
      behaviour tests/anton_test.py, tests/widget_test.py and
      tests/engine_test.py check with Euclidean 1.2 when data/ has it.
  tests/fixtures/lanelfo/lanelfo.epr     LANE LFO: a Lua LFO to a data pipe
      (a lane), its controls on page LFO, a Config page, its pipe's name
      persisted with persistJson()/recallJson(). What the same tests check
      with Send LFO.

Their scripts (stepgrid.lua, lanelfo.lua) are written by hand beside them;
this makes the .epr files (the layout: the mk2's 6 x 6 grid).

    tools/make_ci_fixtures.py            write the .epr files
    tools/make_ci_fixtures.py --check    exit 1 when a written file is not
                                         what this makes

Standard library only; the output is deterministic. Copyright (C) 2026 the
Anton authors, GPL-3.0-only.
"""
import argparse
import json
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
FIXTURES = REPO / "tests" / "fixtures"

WHITE, RED, ORANGE, BLUE, GREEN, PURPLE = "FFFFFF", "F45C51", "F49500", "529DEC", "03A598", "C44795"


def bounds(row, column, span=1, rows=1):
    """a control's bounds in the mk2's grid (rows and columns from 0)"""
    return [20 + 167 * column, 28 + 90 * row, 146 + 167 * (span - 1), 56 + 90 * (rows - 1)]


def frame(row, column, span, rows):
    """a group's frame around rows x span cells"""
    return [14 + 167 * column, 6 + 90 * row, 158 + 167 * (span - 1), 81 + 90 * (rows - 1)]


class Preset:
    def __init__(self, name, project):
        self.preset = {"version": 2, "name": name, "projectId": project, "pages": [],
                       "devices": [{"id": 1, "name": "GENERIC", "port": 1, "channel": 1}],
                       "overlays": [], "groups": [], "controls": []}
        self.parameter = 0

    def page(self, page_id, name):
        self.preset["pages"].append({"id": page_id, "name": name})

    def overlay(self, labels):
        overlay_id = len(self.preset["overlays"]) + 1
        self.preset["overlays"].append(
            {"id": overlay_id, "items": [{"value": i, "label": t} for i, t in enumerate(labels)]})
        return overlay_id

    def value(self, value_id="value", lo=0, hi=127, default=0, overlay=None):
        self.parameter += 1
        v = {"id": value_id, "min": lo, "max": hi, "defaultValue": default,
             "message": {"deviceId": 1, "type": "virtual", "parameterNumber": self.parameter,
                         "min": lo, "max": hi}}
        if overlay:
            v["overlayId"] = overlay
        return v

    def control(self, cid, page, row, column, kind, name, colour, values, span=1, rows=1,
                knob=None):
        """knob: the valueId of the control's knob (the pot under its cell), None: no knob"""
        c = {"id": cid, "type": kind, "name": name, "color": colour,
             "bounds": bounds(row, column, span, rows), "pageId": page,
             "controlSetId": row // 2 + 1, "visible": True, "values": values}
        if knob:
            c["inputs"] = [{"potId": (row % 2) * 6 + column + 1, "valueId": knob}]
        self.preset["controls"].append(c)
        return c

    def fader(self, cid, page, row, column, name, colour, lo=0, hi=127, default=0, knob=True):
        return self.control(cid, page, row, column, "fader", name, colour,
                            [self.value(lo=lo, hi=hi, default=default)],
                            knob="value" if knob else None)

    def choice(self, cid, page, row, column, name, colour, labels, default=0, knob=True):
        return self.control(cid, page, row, column, "list", name, colour,
                            [self.value(hi=len(labels) - 1, default=default,
                                        overlay=self.overlay(labels))],
                            knob="value" if knob else None)

    def pad(self, cid, page, row, column, name, colour):
        self.parameter += 1
        return self.control(cid, page, row, column, "pad", name, colour, [
            {"id": "value", "defaultValue": "off",
             "message": {"deviceId": 1, "type": "virtual", "parameterNumber": self.parameter,
                         "offValue": 0, "onValue": 1}}])

    def group(self, gid, page, name, colour, box):
        self.preset["groups"].append({"id": gid, "pageId": page, "name": name, "color": colour,
                                      "bounds": box})

    def text(self):
        return json.dumps(self.preset, indent=1) + "\n"


CHANNEL_COLOURS = [BLUE, ORANGE, GREEN, PURPLE]


def stepgrid():
    """STEP GRID (ids in stepgrid.lua's header)"""
    p = Preset("STEP GRID", "anton-stepgrid")
    for page_id, name in ((1, "Patterns"), (2, "Channels"), (3, "Modulation"), (4, "Config")):
        p.page(page_id, name)
    # page 1: the transport row, then the grid over rows 2-6
    p.fader(1, 1, 0, 0, "TEMPO", WHITE, 40, 240, 120)
    p.fader(2, 1, 0, 1, "LEVEL", WHITE, 0, 127, 110)
    p.choice(3, 1, 0, 2, "CLOCK", WHITE, ["INTERNAL", "MIDI"])
    p.control(4, 1, 0, 3, "custom", "QUICK MODE", WHITE, [p.value(hi=3)], knob="value")
    p.control(5, 1, 0, 4, "custom", "RUN", GREEN, [p.value(hi=1)])
    p.fader(7, 1, 0, 5, "SWING", WHITE, 0, 50, 0)
    p.control(10, 1, 1, 0, "custom", "PATTERNS", BLUE,
              [p.value("en%d" % ch, 0, 1, 1) for ch in range(1, 5)] + [p.value("sel", 1, 4, 1)],
              span=6, rows=5, knob="sel")
    # page 2: a row per channel
    for ch in range(1, 5):
        row, colour = ch - 1, CHANNEL_COLOURS[ch - 1]
        p.fader(10 + ch, 2, row, 0, "CH%d PULSES" % ch, colour, 0, 16, [4, 2, 6, 3][ch - 1])
        p.fader(20 + ch, 2, row, 1, "CH%d ROTATE" % ch, colour, 0, 15, [0, 4, 1, 2][ch - 1])
        p.fader(30 + ch, 2, row, 2, "CH%d NOTE" % ch, colour, 0, 127, [36, 38, 42, 46][ch - 1])
        p.fader(40 + ch, 2, row, 3, "CH%d VELO" % ch, colour, 1, 127, 100)
        p.fader(50 + ch, 2, row, 4, "CH%d GATE" % ch, colour, 1, 100, 50)
        p.control(60 + ch, 2, row, 5, "custom", "CH%d RING" % ch, colour, [p.value(hi=1)])
    # page 3: a modulation card per channel, in two frames
    for ch in range(1, 5):
        row, colour = ch - 1, CHANNEL_COLOURS[ch - 1]
        p.control(70 + ch, 3, row, 0, "custom", "CH%d MOD" % ch, colour,
                  [p.value("depth", 0, 127, 0), p.value("on", 0, 1, 0)], span=2, knob="depth")
        p.choice(80 + ch, 3, row, 2, "CH%d DEST" % ch, colour, ["VELO", "GATE", "NOTE"])
        p.choice(90 + ch, 3, row, 3, "CH%d SHAPE" % ch, colour, ["SINE", "TRIANGLE", "RANDOM"])
    p.group(1, 3, "CH1 / CH2 MODULATION", WHITE, frame(0, 0, 4, 2))
    p.group(2, 3, "CH3 / CH4 MODULATION", WHITE, frame(2, 0, 4, 2))
    # page 4: the MIDI channel and the pattern memory
    p.fader(100, 4, 0, 0, "MIDI CH", WHITE, 1, 16, 10)
    p.choice(101, 4, 0, 1, "OUTPUT", WHITE, ["PORT 1", "PORT 2"])
    p.pad(102, 4, 0, 2, "CLEAR", RED)["values"][0]["function"] = "onClear"
    p.fader(6, 4, 0, 3, "SLOT", WHITE, 1, 64, 1)
    p.control(103, 4, 1, 0, "custom", "MEMORY", WHITE, [p.value(hi=1)], span=3, rows=2)
    return p


def lanelfo():
    """LANE LFO (ids in lanelfo.lua's header)"""
    p = Preset("LANE LFO", "anton-lanelfo")
    p.page(1, "LFO")
    p.page(2, "Config")
    p.fader(1, 1, 0, 0, "RATE", BLUE, 1, 200, 50)
    p.fader(2, 1, 0, 1, "DEPTH", BLUE, 0, 127, 125)
    p.choice(3, 1, 0, 2, "SHAPE", BLUE, ["SINE", "TRIANGLE", "SQUARE", "SAW"])
    p.fader(4, 1, 0, 3, "PHASE", BLUE, 0, 127, 0)
    p.fader(5, 1, 0, 4, "SMOOTH", BLUE, 0, 100, 0)
    p.control(6, 1, 0, 5, "custom", "SCOPE", BLUE, [p.value(hi=1)])
    # the Config page: touch only (no knobs)
    p.pad(10, 2, 0, 0, "CC OUT", ORANGE)
    p.fader(11, 2, 0, 1, "CHANNEL", ORANGE, 1, 16, 1, knob=False)
    p.fader(12, 2, 0, 2, "CC", ORANGE, 0, 127, 74, knob=False)
    p.group(1, 2, "MIDI OUT", ORANGE, frame(0, 0, 3, 1))
    return p


OUTPUTS = {FIXTURES / "stepgrid" / "stepgrid.epr": stepgrid,
           FIXTURES / "lanelfo" / "lanelfo.epr": lanelfo}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    stale = []
    for path, make in OUTPUTS.items():
        text = make().text()
        if args.check:
            if not path.exists() or path.read_text() != text:
                stale.append(path)
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)
            print("wrote %s" % path.relative_to(REPO))
    for path in stale:
        print("stale: %s (run tools/make_ci_fixtures.py)" % path.relative_to(REPO))
    return 1 if stale else 0


if __name__ == "__main__":
    sys.exit(main())
