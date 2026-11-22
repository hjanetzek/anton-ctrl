#!/usr/bin/env python3
"""make_gallery.py - the widget gallery: test presets with every control type,
variant and state the firmware draws, one page per theme, each cell named for
what it shows (tests/fixtures/gallery/, committed; tests/gallery-*.sim).

    tools/make_gallery.py [OUTDIR]      default tests/fixtures/gallery

Deterministic: the same files every run. The grid is the mk2's: 6 columns of
146 x 56 at x 20 + 167 c, 6 rows at y 28 + 90 r; rows 0-1 are control set 1,
2-3 set 2, 4-5 set 3 (so the sets 2 and 3 show dimmed while set 1 is active).

  gallery-faders    faders (default, bipolar, thin, valueOnly, dial) at
                    min/mid/max, long name, fonts, relative, textBox (default,
                    valueOnly, baseline), hidden, an override, a formatter;
                    page 2: vfader; page 3: the colours
  gallery-lists     lists (default, valueOnly, thin), short and long labels,
                    overlays with bitmap items, coloured items
  gallery-pads      pads (momentary, toggle, checkbox, valueOnly) off and on,
                    wide, tall, long names, fonts, colours;
                    page 2: groups (default, highlighted, buttonlike, a line,
                    long labels)
  gallery-envelopes adr, ar, adsr, adssr, ahdsr, dx7envelope in four
                    shapes (flat, ramp, max, typical); page 2: xypad
  gallery-grid      the compact panel's grid: R1C1..R6C6, CC 10 x row + column
  gallery-custom    custom controls painted by Lua (graphics.*: rects,
                    round rects, lines, triangles, circles, ellipses, curves,
                    arcs, text in every face and size, colours); overrides
                    and Lua-hidden controls set in preset.onReady

Standard library only.
"""
import base64
import json
import math
import sys
from pathlib import Path
from typing import Any

PALETTE = ["F45C51", "F49500", "529DEC", "03A598", "C44795", "FFFFFF"]
ODD = ["000000", "808080", "00FFFF", "FFFF00", "7F0000", "123456"]


def bounds(slot, span=1, rows=1):
    row, column = divmod(slot, 6)
    return [20 + 167 * column, 28 + 90 * row, 146 + 167 * (span - 1), 56 + 90 * (rows - 1)]


class Preset:
    def __init__(self, name, project):
        self.preset = {"version": 2, "name": name, "projectId": project, "pages": [],
                       "devices": [{"id": 1, "name": "GALLERY", "port": 1, "channel": 1}],
                       "overlays": [], "groups": [], "controls": []}
        self.cc = 1

    def page(self, page_id, name):
        self.preset["pages"].append({"id": page_id, "name": name})

    def value(self, value_id="value", default=0, minimum=0, maximum=127, **extra):
        message = {"deviceId": 1, "type": "cc7", "parameterNumber": self.cc,
                   "min": 0, "max": 127}
        self.cc += 1
        v = {"id": value_id, "min": minimum, "max": maximum, "defaultValue": default,
             "message": message}
        v.update(extra)
        return v

    def control(self, page: int, slot: int, kind: str, name: str, values: list,
                colour: str | None = None, span: int = 1, rows: int = 1, **extra: Any):
        cid = len(self.preset["controls"]) + 1 + 100 * (page - 1)
        row = slot // 6
        control = {"id": cid, "type": kind, "name": name,
                   "color": colour or PALETTE[(slot + page) % len(PALETTE)],
                   "bounds": bounds(slot, span, rows), "pageId": page,
                   "controlSetId": row // 2 + 1, "visible": True,
                   "inputs": [{"potId": 6 * (row % 2) + slot % 6 + 1,
                               "valueId": values[0]["id"]}] if values else [],
                   "values": values}
        if colour == "":
            del control["color"]  # the firmware's default
        control.update(extra)
        self.preset["controls"].append(control)
        return control

    def overlay(self, items):
        oid = len(self.preset["overlays"]) + 1
        self.preset["overlays"].append({"id": oid, "items": items})
        return oid

    def group(self, page, name, box, colour="FFFFFF", **extra):
        gid = 600 + len(self.preset["groups"]) + 1
        group = {"id": gid, "pageId": page, "name": name, "color": colour, "bounds": box}
        group.update(extra)
        self.preset["groups"].append(group)

    def write(self, directory, stem, lua=None):
        (directory / (stem + ".epr")).write_text(json.dumps(self.preset, indent=1) + "\n")
        lua_file = directory / (stem + ".lua")
        if lua:
            lua_file.write_text(lua)
        elif lua_file.exists():
            lua_file.unlink()


def bitmap(draw):
    """A 48 x 18 one-bit icon, the overlay item format: 6 bytes a row, the
    leftmost pixel in the lowest bit, base64."""
    data = bytearray(6 * 18)
    for y in range(18):
        for x in range(48):
            if draw(x, y):
                data[y * 6 + x // 8] |= 1 << (x % 8)
    return base64.b64encode(bytes(data)).decode()


ICONS = {
    "SINE": bitmap(lambda x, y: abs(y - (8.5 - 7 * math.sin(x / 47 * 2 * math.pi))) < 1.0),
    "SQUARE": bitmap(lambda x, y: (y in (2, 15)
                                   and ((x < 24) == (y == 2))) or x in (0, 24, 47) and 2 <= y <= 15),
    "SAW": bitmap(lambda x, y: abs(y - (15 - (x % 24) * 13 / 23)) < 1.0 or (x == 24 and y >= 2)),
    "TRIANGLE": bitmap(lambda x, y: abs(y - (15 - 13 * (1 - abs(x - 23.5) / 23.5))) < 1.0),
    "NOISE": bitmap(lambda x, y: ((x * 7919 + y * 104729) % 13) < 3),
    "FRAME": bitmap(lambda x, y: x in (0, 47) or y in (0, 17) or (x - y * 2) % 12 == 0),
}


def faders():
    p = Preset("GALLERY FADERS", "gallery-faders")
    p.page(1, "FADERS")
    for column, (variant, mode, label) in enumerate([("", "unipolar", "DEF"),
                                                     ("", "bipolar", "BIP"),
                                                     ("thin", "unipolar", "THIN"),
                                                     ("valueOnly", "unipolar", "VALONLY"),
                                                     ("dial", "unipolar", "DIAL"),
                                                     ("dial", "bipolar", "DIAL BIP")]):
        for row, (level, default) in enumerate([("MIN", 0), ("MID", 64), ("MAX", 127)]):
            minimum = -64 if mode == "bipolar" else 0
            maximum = 63 if mode == "bipolar" else 127
            d = {"MIN": minimum, "MID": (minimum + maximum + 1) // 2, "MAX": maximum}[level]
            extra: dict[str, Any] = {"mode": mode}
            if variant:
                extra["variant"] = variant
            p.control(1, row * 6 + column, "fader", "%s %s" % (label, level),
                      [p.value(default=d, minimum=minimum, maximum=maximum)], **extra)
    # row 3 (control set 2): names, fonts, the other types
    p.control(1, 18, "fader", "A NAME FAR TOO LONG TO FIT", [p.value(default=90)])
    p.control(1, 19, "fader", "FONT HUGE", [p.value(default=90)],
              font={"size": "huge", "weight": "bold"})
    p.control(1, 20, "fader", "FONT SMALL", [p.value(default=90)], font={"size": "small"})
    p.control(1, 21, "fader", "MONO", [p.value(default=90)],
              font={"size": "large", "spacing": "monospaced"})
    p.control(1, 22, "relative", "RELATIVE", [p.value()])
    p.control(1, 23, "textBox", "TEXT BOX", [p.value()])
    # row 4 (control set 3)
    p.control(1, 24, "fader", "HIDDEN (BLANK)", [p.value(default=50)], visible=False)
    p.control(1, 25, "fader", "FORMATTED", [p.value(default=33, formatter="formatHz")])
    p.control(1, 26, "fader", "OVERRIDE", [p.value(default=70)])
    p.control(1, 27, "fader", "RANGE -1000..1000",
              [p.value(default=250, minimum=-1000, maximum=1000)], mode="bipolar")
    p.control(1, 28, "fader", "OVERLAY", [p.value(default=1, maximum=2,
                                                  overlayId=p.overlay(
                                                      [{"value": 0, "label": "OFF"},
                                                       {"value": 1, "label": "HALF"},
                                                       {"value": 2, "label": "FULL"}]))])
    p.control(1, 29, "fader", "STEP 1/4", [p.value(default=2, maximum=4)])
    # row 5 (control set 3): textBox variants, the defaults
    p.control(1, 30, "textBox", "TEXT VALONLY", [p.value(default=5)], variant="valueOnly")
    p.control(1, 31, "textBox", "TEXT BASELINE", [p.value(default=5)], variant="baseline")
    p.control(1, 32, "fader", "NO MODE", [p.value(default=30)])
    p.control(1, 33, "fader", "NO COLOUR", [p.value(default=30)], colour="")
    p.control(1, 34, "fader", "VALONLY BIP", [p.value(default=10, minimum=-64, maximum=63)],
              variant="valueOnly", mode="bipolar")
    p.control(1, 35, "fader", "THIN BIP", [p.value(default=-30, minimum=-64, maximum=63)],
              variant="thin", mode="bipolar")
    p.page(2, "VERTICAL")
    for column, default in enumerate([0, 40, 90]):
        p.control(2, column * 2, "vfader", "VFADER %d" % default,
                  [p.value(v, default + i * 10) for i, v in enumerate(["f1", "f2", "f3", "f4"])],
                  span=2, rows=2)
    p.page(3, "COLOURS")
    for i, colour in enumerate(PALETTE + ODD):
        p.control(3, i, "fader", colour, [p.value(default=20 + 8 * i)], colour=colour)
    for i, colour in enumerate(PALETTE + ODD):
        p.control(3, 12 + i, "pad", colour, [pad_value(p, "on" if i % 2 else "off")],
                  colour=colour, mode="toggle")
    lua = '''-- the gallery's faders (tools/make_gallery.py)
function formatHz(valueObject, value)
    return string.format("%d.%d Hz", value // 10, value % 10)
end

function preset.onReady()
    controls.get(27):setOverride("OVERRIDDEN")
end
'''
    return p, lua


def pad_value(p, state):
    v = p.value(default=state)
    v.pop("min")
    v.pop("max")
    v["message"].update({"offValue": 0, "onValue": 127})
    v["message"].pop("min")
    v["message"].pop("max")
    return v


def lists():
    p = Preset("GALLERY LISTS", "gallery-lists")
    p.page(1, "LISTS")
    short = p.overlay([{"value": 0, "label": "A"}, {"value": 1, "label": "B"},
                       {"value": 2, "label": "C"}])
    long = p.overlay([{"value": 0, "label": "A VERY LONG ITEM LABEL"},
                      {"value": 1, "label": "ANOTHER LONG LABEL HERE"},
                      {"value": 2, "label": "THIRD"}])
    icons = p.overlay([{"value": i, "label": name, "bitmap": ICONS[name]}
                       for i, name in enumerate(ICONS)])
    icons_only = p.overlay([{"value": i, "label": "", "bitmap": ICONS[name]}
                            for i, name in enumerate(ICONS)])
    coloured = p.overlay([{"value": i, "label": "COLOUR %d" % i, "color": c}
                          for i, c in enumerate(["F45C51", "03A598", "FFFF00"])])
    many = p.overlay([{"value": i, "label": "ITEM %02d" % i} for i in range(40)])
    rows = [("", "DEF"), ("valueOnly", "VALONLY"), ("thin", "THIN")]
    sets = [(short, "SHORT", 1), (long, "LONG", 0), (icons, "ICON+LBL", 2),
            (icons_only, "ICON", 4), (coloured, "COLOURED", 1), (many, "40 ITEMS", 39)]
    for row, (variant, vlabel) in enumerate(rows):
        for column, (overlay, olabel, default) in enumerate(sets):
            extra: dict[str, Any] = {"variant": variant} if variant else {}
            items = len(p.preset["overlays"][overlay - 1]["items"])
            p.control(1, row * 6 + column, "list", "%s %s" % (vlabel, olabel),
                      [p.value(default=default, maximum=items - 1, overlayId=overlay)], **extra)
    p.control(1, 18, "list", "FIRST ITEM", [p.value(default=0, maximum=39, overlayId=many)])
    p.control(1, 19, "list", "LAST ITEM", [p.value(default=39, maximum=39, overlayId=many)])
    p.control(1, 20, "list", "NO OVERLAY", [p.value(default=3, maximum=7)])
    p.control(1, 21, "list", "BASELINE", [p.value(default=1, maximum=2, overlayId=short)],
              variant="baseline")
    return p, None


def pads():
    p = Preset("GALLERY PADS", "gallery-pads")
    p.page(1, "PADS")
    for column, (mode, variant, label) in enumerate([("momentary", None, "MOMENT"),
                                                     ("toggle", None, "TOGGLE"),
                                                     ("toggle", "checkbox", "CHECKBOX"),
                                                     ("toggle", "valueOnly", "VALONLY")]):
        for row, state in enumerate(["off", "on"]):
            extra: dict[str, Any] = {"mode": mode}
            if variant:
                extra["variant"] = variant
            p.control(1, row * 6 + column, "pad", "%s %s" % (label, state.upper()),
                      [pad_value(p, state)], **extra)
    p.control(1, 4, "pad", "WIDE PAD", [pad_value(p, "on")], mode="toggle", span=2)
    p.control(1, 10, "pad", "LONG PAD NAME THAT IS CUT", [pad_value(p, "off")], mode="toggle")
    p.control(1, 11, "pad", "FONT LARGE", [pad_value(p, "on")], mode="toggle",
              font={"size": "large"})
    p.control(1, 12, "pad", "TALL", [pad_value(p, "off")], mode="toggle", rows=2)
    p.control(1, 13, "pad", "CHECKBOX MOMENT", [pad_value(p, "on")], mode="momentary",
              variant="checkbox")
    for i, colour in enumerate(PALETTE):
        p.control(1, 24 + i, "pad", "PAD %s" % colour, [pad_value(p, "on" if i % 2 else "off")],
                  colour=colour, mode="toggle")
    p.page(2, "GROUPS")
    # groups sit in the label bands (y 6 + 90 r) above the control rows
    p.group(2, "DEFAULT GROUP", [14, 6, 325, 80])
    p.group(2, "HIGHLIGHTED", [348, 6, 325, 80], variant="highlighted", colour="529DEC")
    p.group(2, "BUTTONLIKE", [682, 6, 325, 80], variant="buttonlike", colour="F45C51")
    p.group(2, "BUTTONLIKE BLACK", [14, 96, 325, 80], variant="buttonlike", colour="000000")
    p.group(2, "A LINE GROUP", [348, 96, 325, 16])
    p.group(2, "BUTTONLIKE THIN", [682, 96, 325, 24], variant="buttonlike", colour="529DEC")
    p.group(2, "A GROUP LABEL FAR TOO LONG FOR ITS BOX AT ALL", [14, 186, 158, 80])
    p.group(2, "", [181, 186, 158, 80])
    p.group(2, "LARGE FONT", [348, 186, 325, 80], font={"size": "large", "weight": "bold"})
    p.group(2, "COLOURED", [682, 186, 325, 80], colour="03A598")
    p.control(2, 0, "fader", "IN DEFAULT", [p.value(default=40)])
    p.control(2, 2, "fader", "IN HIGHLIGHT", [p.value(default=80)])
    return p, None


def envelopes():
    p = Preset("GALLERY ENVELOPES", "gallery-envelopes")
    p.page(1, "ENVELOPES")
    kinds = [("adr", ["attack", "decay", "release"]),
             ("ar", ["attack", "release"]),
             ("adsr", ["attack", "decay", "sustain", "release"]),
             ("adssr", ["attack", "decay", "break", "slope", "sustain", "release"]),
             ("ahdsr", ["attack", "hold", "decay", "sustain", "release"]),
             ("dx7envelope", ["l1", "r1", "l2", "r2", "l3", "r3", "l4", "r4"])]
    # a typical contour of each (the DX7's rates count down: 127 is instant)
    typical = {"adr": [30, 60, 90], "ar": [20, 100], "adsr": [20, 50, 80, 60],
               "adssr": [20, 40, 90, 60, 50, 70], "ahdsr": [20, 30, 40, 70, 60],
               "dx7envelope": [127, 100, 90, 70, 70, 60, 0, 80]}
    shapes = [("FLAT", lambda kind, i, n: 0),
              ("RAMP", lambda kind, i, n: int(127 * (i + 1) / n)),
              ("MAX", lambda kind, i, n: 127),
              ("TYPICAL", lambda kind, i, n: typical[kind][i])]
    short = {"dx7envelope": "DX7"}
    for column, (kind, ids) in enumerate(kinds):
        for row, (shape, f) in enumerate(shapes):
            values = [p.value(v, f(kind, i, len(ids))) for i, v in enumerate(ids)]
            p.control(1, row * 6 + column, kind,
                      "%s %s" % (short.get(kind, kind.upper()), shape), values)
    p.page(2, "XY")
    for column, (x, y) in enumerate([(0, 0), (64, 64), (127, 127)]):
        p.control(2, column * 2, "xypad", "XY %d %d" % (x, y),
                  [p.value("x", x), p.value("y", y)], span=2, rows=2)
    return p, None


def custom():
    p = Preset("GALLERY CUSTOM", "gallery-custom")
    p.page(1, "CUSTOM")
    names = ["SHAPES", "ARCS", "TEXT FACES", "TEXT SIZES", "COLOURS", "CURVES"]
    for column, name in enumerate(names):
        p.control(1, column, "custom", name, [p.value()], span=1, rows=2)
    p.control(1, 18, "custom", "WIDE TEXT", [p.value()], span=3, rows=2)
    p.control(1, 21, "custom", "GRID", [p.value()], span=3, rows=2)
    p.control(1, 30, "fader", "LUA HIDDEN", [p.value(default=60)])
    p.control(1, 31, "fader", "LUA OVERRIDE", [p.value(default=60)])
    p.control(1, 32, "fader", "LUA RENAMED", [p.value(default=60)])
    p.control(1, 33, "fader", "LUA RECOLOURED", [p.value(default=60)])
    lua = '''-- the gallery's custom controls (tools/make_gallery.py): every graphics.*
-- call, in fixed places, so a screenshot shows each
local W, H = 146, 146

local function shapes(c)
    graphics.setColor(0xF45C51)
    graphics.drawRect(4, 4, 60, 30)
    graphics.fillRect(70, 4, 60, 30)
    graphics.setColor(0x529DEC)
    graphics.drawRoundRect(4, 40, 60, 30, 8)
    graphics.fillRoundRect(70, 40, 60, 30, 8)
    graphics.setColor(0x03A598)
    graphics.drawTriangle(4, 110, 34, 76, 64, 110)
    graphics.fillTriangle(70, 110, 100, 76, 130, 110)
    graphics.setColor(0xFFFFFF)
    graphics.drawLine(4, 118, 140, 140)
    graphics.drawLine(4, 140, 140, 118)
    graphics.drawPixel(72, 129)
end

local function arcs(c)
    graphics.setColor(0xF49500)
    graphics.drawArc(36, 36, 30, 0, 90)
    graphics.drawArc(108, 36, 30, 45, 315, 6)
    graphics.setColor(0xC44795)
    graphics.drawCircle(36, 108, 28)
    graphics.fillCircle(108, 108, 28)
end

local function faces(c)
    local y = 4
    for _, face in ipairs({ FONT_REGULAR, FONT_BOLD }) do
        for _, spacing in ipairs({ SPACING_PROPORTIONAL, SPACING_MONOSPACED }) do
            graphics.setColor(0xFFFFFF)
            graphics.print(2, y, "Face 0123", W - 4, ALIGN_LEFT, face, MEDIUM, spacing)
            y = y + 30
        end
    end
end

local function sizes(c)
    local y = 2
    for _, size in ipairs({ SMALL, MEDIUM, LARGE }) do
        graphics.setColor(0xFFFFFF)
        graphics.print(2, y, "Ag 12", W - 4, ALIGN_CENTER, FONT_REGULAR, size)
        y = y + graphics.getTextHeight(FONT_REGULAR, size) + 6
    end
    graphics.print(2, y, "99", W - 4, ALIGN_RIGHT, FONT_BOLD, HUGE)
end

local function colours(c)
    local palette = { 0xF45C51, 0xF49500, 0x529DEC, 0x03A598, 0xC44795, 0xFFFFFF,
                      0x000000, 0x808080, 0x00FFFF, 0xFFFF00, 0x7F0000, 0x123456 }
    for i, colour in ipairs(palette) do
        local x = ((i - 1) % 3) * 48
        local y = ((i - 1) // 3) * 36
        graphics.setColor(colour)
        graphics.fillRect(x + 2, y + 2, 44, 32)
    end
    graphics.setColor(graphics.blend(0xF45C51, 0x529DEC, 0.5))
    graphics.fillRect(2, 146 - 6, 140, 4)
end

local function curves(c)
    graphics.setColor(0x529DEC)
    for segment = 0, 3 do
        graphics.fillCurve(40 + (segment % 2) * 60, 40 + (segment // 2) * 60, 30, segment)
    end
    graphics.setColor(0xFFFFFF)
    graphics.drawEllipse(72, 72, 60, 20)
    graphics.fillEllipse(72, 72, 20, 8)
end

local function wide(c)
    graphics.setColor(0xFFFFFF)
    graphics.print(0, 10, "Left aligned text", 480, ALIGN_LEFT, FONT_REGULAR, LARGE)
    graphics.print(0, 50, "Centred text", 480, ALIGN_CENTER, FONT_BOLD, LARGE)
    graphics.print(0, 90, "Right aligned text", 480, ALIGN_RIGHT, FONT_REGULAR, LARGE)
end

local function grid(c)
    graphics.setColor(0x313131)
    for x = 0, 480, 20 do graphics.drawLine(x, 0, x, 145) end
    for y = 0, 145, 20 do graphics.drawLine(0, y, 479, y) end
    graphics.setColor(0xF45C51)
    graphics.drawLine(0, 0, 479, 145)
    graphics.drawLine(0, 145, 479, 0)
end

local painters = { [1] = shapes, [2] = arcs, [3] = faces, [4] = sizes, [5] = colours,
                   [6] = curves, [7] = wide, [8] = grid }

function preset.onReady()
    for id, painter in pairs(painters) do
        controls.get(id):setPaintCallback(painter)
    end
    controls.get(9):setVisible(false)
    controls.get(10):setOverride("OVERRIDE")
    controls.get(11):setName("RENAMED")
    controls.get(12):setColor(0xFFFF00)
end
'''
    return p, lua


def grid():
    """the compact panel's test grid: page 1 full, a fader per cell named
    for its row and column (R1C1 .. R6C6) whose CC is 10 x row + column, so
    a knob turn says on the MIDI out which cell it moved; page 2 one row"""
    p = Preset("GALLERY GRID", "gallery-grid")
    p.page(1, "GRID")
    for slot in range(36):
        row, column = divmod(slot, 6)
        v = p.value(default=0)
        v["message"]["parameterNumber"] = 10 * (row + 1) + column + 1
        p.control(1, slot, "fader", "R%dC%d" % (row + 1, column + 1), [v])
    p.page(2, "SECOND")
    for column in range(6):
        v = p.value(default=0)
        v["message"]["parameterNumber"] = 70 + column + 1
        p.control(2, column, "fader", "P2C%d" % (column + 1), [v])
    return p, None


def main():
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else \
        Path(__file__).resolve().parent.parent / "tests" / "fixtures" / "gallery"
    out.mkdir(parents=True, exist_ok=True)
    for stem, make in [("gallery-faders", faders), ("gallery-lists", lists),
                       ("gallery-pads", pads), ("gallery-envelopes", envelopes),
                       ("gallery-custom", custom), ("gallery-grid", grid)]:
        preset, lua = make()
        preset.write(out, stem, lua)
        print("%s/%s.epr: %d controls, %d groups, %d pages" % (
            out, stem, len(preset.preset["controls"]), len(preset.preset["groups"]),
            len(preset.preset["pages"])))
    return 0


if __name__ == "__main__":
    sys.exit(main())
