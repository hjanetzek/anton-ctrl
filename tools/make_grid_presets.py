#!/usr/bin/env python3
"""make_grid_presets.py - the test presets for zynthian's Grid layout
(tests/fixtures/grid, README.md there): editor projects (.eproj,
schemaVersion 3) whose pages hold the corners of a native page: empty rows
in the middle and at the ends, an empty page, wide and tall controls, a Lua
widget, groups over parts of rows and over two rows, pads, lists, Lua
formatters, a hidden control, a lane; one for the mk2 (6 x 6) and one for
the Mini (4 x 2, its context buttons, a switch callback).

    tools/make_grid_presets.py            write tests/fixtures/grid/*.eproj
    tools/make_grid_presets.py --check    exit 1 when a written file is not
                                          what this makes

Their recorded page views (tools/record_page_views.py) are beside them;
tests/grid_fixtures_test.py checks both. Standard library only; the output
is deterministic. Copyright (C) 2026 the Anton authors, GPL-3.0-only.
"""
import argparse
import json
import sys
from pathlib import Path

sys.dont_write_bytecode = True

REPO = Path(__file__).resolve().parent.parent
OUT = REPO / "tests" / "fixtures" / "grid"

WHITE, RED, ORANGE, BLUE, GREEN, PURPLE = "FFFFFF", "F45C51", "F49500", "529DEC", "03A598", "C44795"

LICENSE = """--
-- Copyright (C) 2026 the Anton authors. Free software under the GNU General
-- Public License, version 3 (GPL-3.0-only), as the rest of Anton.
"""


def message(ref, lo, hi):
    return {"type": "virtual", "deviceId": 1, "parameterNumber": ref, "min": 0, "max": hi - lo}


def fader(ref, name, color, lo=0, hi=127, default=0, formatter=None, span=1, visible=True):
    value = {"id": "value", "min": lo, "max": hi, "defaultValue": default,
             "message": message(ref, lo, hi)}
    if formatter:
        value["formatter"] = formatter
    return {"reference": ref, "type": "fader", "name": name, "color": color,
            "visible": visible, "span": span, "values": [value]}


def choice(ref, name, color, items, default=0):
    value = {"id": "value", "min": 0, "max": len(items) - 1, "defaultValue": default,
             "message": message(ref, 0, len(items) - 1),
             "textValues": [{"value": i, "label": label} for i, label in enumerate(items)]}
    return {"reference": ref, "type": "list", "name": name, "color": color, "visible": True,
            "values": [value]}


def pad(ref, name, color, mode="toggle", default="off"):
    value = {"id": "value", "defaultValue": default,
             "message": {"type": "virtual", "deviceId": 1, "parameterNumber": ref,
                         "offValue": 0, "onValue": 1}}
    return {"reference": ref, "type": "pad", "mode": mode, "name": name, "color": color,
            "visible": True, "values": [value]}


def custom(ref, name, color, span=1, vspan=0, hi=127, default=0):
    """a Custom control (a Lua widget once the script gives it a paint callback)"""
    return {"reference": ref, "type": "custom", "name": name, "color": color, "visible": True,
            "span": span, "vspan": vspan,
            "values": [{"id": "value", "min": 0, "max": hi, "defaultValue": default,
                        "message": message(ref, 0, hi)}]}


def lfo(tile):
    """a control of the LFO: its value function onLfo"""
    tile["values"][0]["function"] = "onLfo"
    return tile


def label(ref, name, color, span=1, vspan=0):
    return {"reference": ref, "type": "label", "name": name, "color": color, "span": span,
            "vspan": vspan}


# --- Grid_Test: the mk2 (6 x 6; rows and columns from 0 here, from 1 in the page views) ---

MK2_LUA = """-- Grid Test: a test preset for zynthian's Grid layout (tests/fixtures/grid,
-- made by tools/make_grid_presets.py: edit that, not this). Its page views are
-- recorded in grid-test-pages-native.json.
--
-- Page 1's Scope is a Lua widget (a paint callback); Tune, Rate and Depth have
-- Lua formatters; RATE, DEPTH and SHAPE drive an LFO of Anton's modulation
-- engine on the lane "Grid LFO" (-1..1; no control is modulated, so the
-- page views hold still).
""" + LICENSE + """
local DEV = 1
local SCOPE, RATE, DEPTH, SHAPE = 5, 9, 10, 11
local SHAPES = { "sine", "triangle", "square" }
local lfo = nil

local function param(id, low)
    return parameterMap.get(DEV, PT_VIRTUAL, id) + (low or 0)
end

function fmtTune(valueObject, value)
    return value == 0 and "0 st" or string.format("%+d st", value)
end

function fmtRate(valueObject, value)
    return string.format("%.1f Hz", value / 10)
end

function fmtSigned(valueObject, value)
    return value == 0 and "0%" or string.format("%+d%%", value)
end

local function options()
    return { shape = SHAPES[param(SHAPE) + 1], rate = param(RATE, 1) / 10,
             depth = param(DEPTH, -100) / 100, bipolar = true }
end

function onLfo(valueObject, value)
    if lfo then
        lfo:set(options())
    end
end

local function paintScope(c)
    local b = c:getBounds()
    graphics.setColor(0x529DEC)
    graphics.drawRect(0, 0, b[3], b[4])
    graphics.drawLine(0, b[4] // 2, b[3] - 1, b[4] // 2)
end

function preset.onReady()
    controls.get(SCOPE):setPaintCallback(paintScope)
    if modulation then
        local o = options()
        o.target = { pipe = "Grid LFO" }
        lfo = modulation.lfo(o)
    end
end
"""


def grid_test():
    pages = [
        ("Main", [
            # rows 1 and 2 (control set 1) hold only a hidden control: the page's first shown
            # controller, zynthian's screen 0, is on row 3 (control set 2)
            (0, 0, fader(1, "Hidden", WHITE, visible=False)),
            (2, 1, fader(2, "Wide", BLUE, default=64, span=2)),
            (2, 3, choice(3, "Wave", BLUE, ["Sine", "Triangle", "Saw", "Square"], 2)),
            (2, 4, fader(4, "Tune", BLUE, -24, 24, 7, "fmtTune")),
            (2, 5, custom(5, "Scope", BLUE, vspan=1, default=32)),
            (3, 0, pad(6, "Trigger", ORANGE, "momentary")),
            (3, 1, pad(7, "Hold", ORANGE, "toggle", "on")),
            (3, 2, fader(8, "Sweep", GREEN, default=100, span=3)),
            (4, 0, lfo(fader(9, "Rate", PURPLE, 1, 100, 20, "fmtRate"))),
            (4, 1, lfo(fader(10, "Depth", PURPLE, -100, 100, -50, "fmtSigned"))),
            (5, 0, lfo(choice(11, "Shape", PURPLE, ["Sine", "Triangle", "Square"], 1))),
        ], [
            (2, 1, label(100, "Voice", BLUE, 4)),
            (2, 5, label(101, "Widget", BLUE, 1)),
            (3, 2, label(102, "Sweep", GREEN, 3)),
            (4, 0, label(103, "Lane", PURPLE, 3, 2)),   # a frame over rows 5 and 6
        ]),
        ("Ends", [   # rows 5 and 6 empty
            (0, 0, fader(20, "R1 C1", BLUE)), (0, 1, fader(21, "R1 C2", BLUE)),
            (0, 2, fader(22, "R1 C3", RED)), (0, 3, fader(23, "R1 C4", RED)),
            (0, 4, fader(24, "R1 C5", BLUE)), (0, 5, fader(25, "R1 C6", BLUE)),
            (1, 0, fader(26, "R2 C1", GREEN)), (1, 1, fader(27, "R2 Wide", GREEN, span=2)),
            (1, 3, pad(28, "R2 Pad", GREEN)),
            (2, 0, fader(29, "R3 C1", ORANGE)), (2, 1, fader(30, "R3 C2", ORANGE)),
            (2, 2, fader(31, "R3 C3", ORANGE)), (2, 3, fader(32, "R3 C4", ORANGE)),
            (3, 0, choice(33, "R4 List", WHITE, ["One", "Two", "Three"])),
            (3, 5, fader(34, "R4 C6", WHITE)),
        ], [
            (0, 2, label(110, "Part", RED, 2)),         # over part of row 1
            (1, 0, label(111, "Two rows", GREEN, 4, 2)),  # a frame over rows 2 and 3
        ]),
        ("Setup", [  # rows 3 and 5 empty (as Acid Machine's setup page)
            (0, 0, choice(40, "Clock", WHITE, ["Internal", "External"])),
            (0, 1, fader(41, "Tempo", WHITE, 40, 240, 120)),
            (0, 3, pad(42, "Send", WHITE)),
            (1, 0, choice(43, "Slide", BLUE, ["Off", "On", "Legato"])),
            (1, 1, fader(44, "Porta", BLUE)), (1, 2, fader(45, "Bend", BLUE, 0, 24, 2)),
            (1, 3, fader(46, "Vel Low", BLUE)), (1, 4, fader(47, "Vel High", BLUE, default=127)),
            (3, 0, fader(48, "Seed 1", GREEN)), (3, 1, fader(49, "Seed 2", GREEN)),
            (3, 2, fader(50, "Seed 3", GREEN)), (3, 3, fader(51, "Seed 4", GREEN)),
            (3, 5, pad(52, "Regen", GREEN, "momentary")),
            (5, 0, pad(53, "Play", ORANGE, "momentary")), (5, 1, pad(54, "Stop", ORANGE, "momentary")),
            (5, 2, pad(55, "Cont", ORANGE, "momentary")), (5, 3, pad(56, "Reset", ORANGE, "momentary")),
        ], [
            (0, 0, label(120, "Clock", WHITE, 6)),
            (1, 0, label(121, "Voice", BLUE, 6)),
            (2, 0, label(122, "Gap", WHITE, 6)),        # a label over the empty row 3
            (3, 0, label(123, "Seed", GREEN, 6)),
            (5, 0, label(124, "Transport", ORANGE, 6)),
        ]),
        ("Empty", [], []),
        ("Tail", [   # rows 1-5 empty
            (5, 0, fader(80, "Last", RED)),
            (5, 1, pad(81, "Last Pad", RED)),
        ], []),
    ]
    return {
        "key": "Grid_Test", "name": "Grid Test", "device": "mk2", "lua": MK2_LUA,
        "description": "A test preset for zynthian's Grid layout: empty rows and pages, wide "
                       "and tall controls, groups, pads, lists, formatters, a hidden control, "
                       "a Lua widget and a lane.",
        "pages": pages,
    }


def mk2_slot(page, row, column, kind):
    return 72 * page + (2 * row + (0 if kind == "label" else 1)) * 6 + column


# --- Grid_Test_Mini: the Mini (4 x 2 and the context buttons; row 2 the buttons here) ---

MINI_LUA = """-- Grid Test Mini: a test preset for zynthian's Grid layout on the Mini's grid
-- (tests/fixtures/grid, made by tools/make_grid_presets.py: edit that, not
-- this). Its page views are recorded in grid-test-mini-pages-native.json.
--
-- Scope (a tall Lua widget) and Mode (a context button) have switch
-- callbacks (a push prints "grid switch ID"); Tune and Depth Lua formatters.
""" + LICENSE + """
function fmtTune(valueObject, value)
    return value == 0 and "0 st" or string.format("%+d st", value)
end

function fmtSigned(valueObject, value)
    return value == 0 and "0%" or string.format("%+d%%", value)
end

local function onSwitch(control, event)
    print(string.format("grid switch %d", control:getId()))
end

local function paint(control)
    local b = control:getBounds()
    graphics.setColor(0x03A598)
    graphics.drawRect(0, 0, b[3], b[4])
end

function preset.onReady()
    local scope = controls.get(3)
    scope:setPaintCallback(paint)
    scope:setSwitchCallback(onSwitch)
    controls.get(8):setSwitchCallback(onSwitch)
end
"""


def grid_test_mini():
    pages = [
        ("Main", [
            (0, 0, fader(1, "Wide", BLUE, default=64, span=2)),
            (0, 2, choice(2, "Wave", BLUE, ["Sine", "Saw", "Square"], 1)),
            (0, 3, custom(3, "Scope", GREEN, vspan=1, default=10)),
            (1, 0, fader(4, "Tune", BLUE, -24, 24, -5, "fmtTune")),
            (1, 1, fader(5, "Depth", BLUE, -100, 100, 25, "fmtSigned")),
            (1, 2, fader(10, "Hidden", WHITE, visible=False)),
            (2, 0, pad(6, "Run", ORANGE, "toggle")),
            (2, 1, pad(7, "Tap", ORANGE, "momentary")),
            (2, 2, custom(8, "Mode", RED, hi=3, default=1)),
            (2, 3, pad(9, "Next", ORANGE, "momentary")),
        ], [
            (0, 0, label(100, "Osc", BLUE, 2)),
            (2, 0, label(101, "Keys", ORANGE, 4)),
        ]),
        ("Upper", [  # the lower row empty, no buttons
            (0, 0, fader(20, "U1", BLUE)), (0, 1, fader(21, "U2", BLUE)),
            (0, 2, fader(22, "U3", BLUE)), (0, 3, fader(23, "U4", BLUE)),
        ], [
            (0, 1, label(110, "Part", BLUE, 2)),
        ]),
        ("Lower", [  # the upper row empty
            (1, 0, choice(30, "L List", GREEN, ["One", "Two"])),
            (1, 1, fader(31, "L Wide", GREEN, span=2)),
            (2, 0, pad(32, "L Pad", ORANGE)),
        ], []),
        ("Empty", [], []),
    ]
    return {
        "key": "Grid_Test_Mini", "name": "Grid Test Mini", "device": "mini", "lua": MINI_LUA,
        "description": "A test preset for zynthian's Grid layout on the Mini's 4 x 2 grid: "
                       "empty rows and pages, a wide and a tall control, context buttons, a "
                       "switch callback, a list, formatters and a hidden control.",
        "pages": pages,
    }


def mini_slot(page, row, column, kind):
    """24 a page: label band, row 0, label band, row 1, label band, the buttons (row 2)"""
    band = 5 if row == 2 and kind != "label" else 2 * row + (0 if kind == "label" else 1)
    return 24 * page + band * 4 + column


def project(spec):
    key, mini = spec["key"], spec["device"] == "mini"
    slot_of = mini_slot if mini else mk2_slot
    tiles, slots = [], []
    for p, (_, controls, labels) in enumerate(spec["pages"]):
        for kind, entries in (("control", controls), ("label", labels)):
            for row, column, tile in entries:
                tile = dict(tile)
                if not tile.get("span", 1) > 1:
                    tile.pop("span", None)
                if not tile.get("vspan"):
                    tile.pop("vspan", None)
                tile["id"] = "%s-%d" % (key.lower(), tile["reference"])
                if kind == "control":
                    tile["deviceId"] = 1
                tiles.append(tile)
                slot = slot_of(p, row, column, kind)
                slots.append({"id": slot, "tile": {"type": "ref", "tileId": tile["id"]}})
    assert len({s["id"] for s in slots}) == len(slots), "two tiles in a slot"
    layout = {
        "id": "mini-4x2" if mini else "mk2-6x6", "targetDevice": spec["device"],
        "name": "4x2" if mini else "6x6",
        "slots": sorted(slots, key=lambda s: s["id"]),
        "pages": {str(p + 1): {"id": str(p + 1), "name": name}
                  for p, (name, _, _) in enumerate(spec["pages"])},
    }
    return {
        "schemaVersion": 3,
        "presetVersion": 1,
        "targetDevice": spec["device"],
        "id": "anton-" + key.lower().replace("_", "-"),
        "name": spec["name"],
        "description": spec["description"],
        "lua": spec["lua"],
        "routerLua": "",
        "devices": [{"id": 1, "name": "Controls", "port": 1, "channel": 1,
                     "instrumentId": "generic-controls"}],
        "tiles": sorted(tiles, key=lambda t: t["reference"]),
        "categories": [],
        "layouts": [layout],
        "firstPageId": 1,
    }


PRESETS = [grid_test, grid_test_mini]


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    stale = []
    for make in PRESETS:
        spec = make()
        text = json.dumps(project(spec), indent=1, ensure_ascii=False) + "\n"
        path = OUT / (spec["key"] + ".eproj")
        if args.check:
            if not path.exists() or path.read_text(encoding="utf-8") != text:
                stale.append(str(path.relative_to(REPO)))
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
            print(path.relative_to(REPO))
    if stale:
        print("not what tools/make_grid_presets.py makes: %s" % ", ".join(stale), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
