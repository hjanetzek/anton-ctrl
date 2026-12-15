#!/usr/bin/env python3
"""eproj_convert.py - an editor project (.eproj) as a preset (.epr) for
build/anton, so a project downloaded from app.electra.one is enough on its
own (TODO.md, "Loading presets").

    tools/eproj_convert.py PROJECT.eproj [-o OUT.epr] [--layout auto|mk2|mini]
                           [--compare EDITOR.epr]

The project holds the controls once ("tiles") and one placement of them per
device ("layouts": mini, mk2, keyboard); the preset holds the controls placed.
This places the tiles of one layout on the mk2's screen, as the editor's own
"mk2 preset" download does for the mk2 layout (checked with --compare against
such a download). --layout auto (the default): the mk2 layout when it has
controls, else the mini one (docs/mini-plan.md).

- mk2 layout: 72 slot ids a page, in 12 bands of 6: a band of group labels
  (y 6 + 90 r) before each of the 6 control rows (y 28 + 90 r); x 20 + 167 c
  (labels 14 + 167 c). A control is 146 x 56, wider by 167 a span and taller
  by 90 a vspan; a label is 158 wide (+167 a span) and 16 high, or
  90 vspan - 9 high when it spans rows. Control set r / 2 + 1, knob
  6 (r % 2) + c + 1 for the tile's primaryValue ("value" without one), unless
  the tile names its own inputs. A control without a colour is white.
  "targetDevice": "mk2".
- mini layout (the Electra One Mini, 800 x 480, 8 push encoders, no touch;
  the geometry assumed from the mini SVG previews): 24 slot ids a page, 6
  bands of 4: a label band, control row 0, a label band, control row 1, a
  label band over the buttons, the four context buttons. Controls 175 x 122
  at x 20 + 196 c, y 36 + 162 r, wider by 196 a span and taller by 162 a
  vspan; labels 175 wide (+196 a span) at y 14 + 162 r, 16 high or
  162 vspan - 9 when they span rows; the context buttons 117 x 51 at
  x 277 + 130 c, y 363. Placed on the mk2 screen scaled by 1024/800 x
  565/440 (the firmware's page view reads the Mini cells back from these
  bounds). The pots are the Mini's own numbers, which the firmware keeps for
  a preset whose "targetDevice" is "mini" (written so): 1-4 the upper row,
  5-8 the lower row (knob 4 r + c + 1 unless the tile names its own
  inputs, which are kept as they are), 9-12 the context buttons
  (9 + c: switch-only pots); one control set.
- a tile with its own "placement" bounds (resized in the editor) keeps them.
- the older format (schemaVersion 2, no layouts; DrivenByMoss): the tiles
  carry their own slotId, and bounds, controlSetId and inputs where the
  editor stored them; those are kept where the bounds agree with the slot
  (3 of 182 in DrivenByMoss do not, and are stale). Its slot ids are the
  mk2 grid above, or the mini's when the project is a Mini one: its
  "layout" names the device ("targetDevice", or "tagetDevice" as the
  editor once spelled it: Mixed Controls), else its own "targetDevice"
  does; --layout does not change that.
- a list's inline items ("textValues") become overlays, numbered in the
  order they first appear, identical lists shared.

Standard library only. The Lua is not touched (tools/eproj_extract.py).
"""
import argparse
import json
import sys
from pathlib import Path

sys.dont_write_bytecode = True

SKIP_KEYS = {"id", "reference", "span", "vspan", "primaryValue", "deviceId", "placement",
             "importOrder"}


def page_entry(page_id, page):
    """A page of the preset: its id and name, and "detail": true for a detail
    page (an Anton extension, pages.showDetail), passed through when the
    project's page entry has it (host/linux/eproj.cpp the same)."""
    entry = {"id": page_id, "name": page.get("name", "")}
    if page.get("detail"):
        entry["detail"] = True
    return entry


def mk2_place(slot, tile, kind):
    page, index = divmod(slot, 72)
    band, column = divmod(index, 6)
    row = band // 2
    span = int(tile.get("span") or 1)
    vspan = int(tile.get("vspan") or 0)
    if kind == "label":
        width = 158 + 167 * (span - 1)
        height = 16 if vspan == 0 else 90 * vspan - 9
        y = 6 + 90 * row if band % 2 == 0 else 6 + 90 * row
        return page + 1, [14 + 167 * column, y, width, height], None
    if band % 2 == 0:
        # a control in a label band: not a place the editor uses
        return None
    width = 146 + 167 * (span - 1)
    height = 56 + 90 * vspan
    return page + 1, [20 + 167 * column, 28 + 90 * row, width, height], (row, column)


MINI_SX, MINI_SY = 1024 / 800, 565 / 440


def mini_scaled(bounds):
    x, y, w, h = bounds
    return [round(x * MINI_SX), round(y * MINI_SY), round(w * MINI_SX), round(h * MINI_SY)]


def mini_bounds(slot, tile, kind):
    """The place in the Mini's own pixels: (page, bounds, cell) as
    mini_place answers, the bounds not scaled."""
    page, index = divmod(slot, 24)
    band, column = divmod(index, 4)
    span = int(tile.get("span") or 1)
    vspan = int(tile.get("vspan") or 0)
    if band == 5:  # the context buttons
        return page + 1, [277 + 130 * column, 363, 117, 51], ("button", column)
    row = band // 2
    width = 175 + 196 * (span - 1)
    if kind == "label":
        height = 16 if vspan == 0 else 162 * vspan - 9
        return page + 1, [20 + 196 * column, 14 + 162 * row, width, height], None
    if band % 2 == 0:
        # a control in a label band: not a place the editor uses
        return None
    return page + 1, [20 + 196 * column, 36 + 162 * row, width, 122 + 162 * vspan], (row, column)


def mini_place(slot, tile, kind):
    placed = mini_bounds(slot, tile, kind)
    if placed is None:
        return None
    page, bounds, cell = placed
    return page, mini_scaled(bounds), cell


def mini_pot(cell):
    """The Mini's pot of a cell: 1-4 the upper row, 5-8 the lower, 9-12 the
    context buttons"""
    if cell[0] == "button":
        return 9 + cell[1]
    return 4 * cell[0] + cell[1] + 1


def project_is_mini(project):
    """An older project's device: its layout's (targetDevice, or the
    editor's old spelling tagetDevice), else its own"""
    layout = project.get("layout")
    if isinstance(layout, dict):
        device = layout.get("targetDevice") or layout.get("tagetDevice")
        if device:
            return device == "mini"
    return project.get("targetDevice") == "mini"


def convert_v2(project):
    """The older project format (schemaVersion 2, no layouts): every tile
    placed by its own slotId on the mk2 grid (72 a page, as the mk2
    layout's) or, for a Mini project, the mini's (24 a page), with its own
    controlSetId and inputs where it has them and its stored bounds agree
    with the slot (where they disagree all three are stale and the cell's
    are used)."""
    mini = project_is_mini(project)
    overlays, overlay_ids, controls, groups = [], {}, [], []

    def overlay_for(items):
        key = json.dumps(items, sort_keys=True)
        if key not in overlay_ids:
            overlay_ids[key] = len(overlays) + 1
            overlays.append({"id": len(overlays) + 1, "items": items})
        return overlay_ids[key]

    for tile in sorted(project.get("tiles", []), key=lambda t: (t.get("slotId") or 0)):
        if "reference" not in tile or tile.get("slotId") is None:
            continue
        kind = tile.get("type")
        placed = (mini_bounds if mini else mk2_place)(tile["slotId"], tile, kind)
        own = tile.get("bounds")
        if placed is None:
            continue
        page, bounds, cell = placed
        # a tile's own bounds (and the controlSetId and inputs stored with
        # them) are kept only where they agree with its slotId: in
        # DrivenByMoss the few that disagree are stale (PAGE 2's would put
        # it on top of PAGE 5); a Mini project's in the Mini's pixels
        stale = bool(own) and list(own) != bounds
        if mini:
            bounds = mini_scaled(bounds)
        if kind == "label":
            groups.append({"id": tile["reference"], "pageId": page,
                           "name": case(tile.get("name", "")), "color": tile.get("color", "FFFFFF"),
                           "bounds": bounds})
            continue
        control = {"id": tile["reference"]}
        for key, value in tile.items():
            if key not in SKIP_KEYS and key not in ("slotId", "categoryId"):
                control[key] = value
        if stale:
            control.pop("inputs", None)
            control.pop("controlSetId", None)
        if isinstance(control.get("name"), str):
            control["name"] = case(control["name"])
        control.setdefault("color", "FFFFFF")
        control["bounds"] = bounds
        control["pageId"] = page
        if mini:
            control.setdefault("controlSetId", 1)
            pot = mini_pot(cell)
        else:
            row, column = cell
            control.setdefault("controlSetId", row // 2 + 1)
            pot = 6 * (row % 2) + column + 1
        if "inputs" not in control and control.get("values"):
            control["inputs"] = [{"potId": pot, "valueId": tile.get("primaryValue") or "value"}]
        values = []
        for value in control.get("values", []):
            value = dict(value)
            items = value.pop("textValues", None)
            if items:
                value["overlayId"] = overlay_for(
                    [{k: v for k, v in item.items() if k != "index"} for item in items])
            values.append(value)
        if values:
            control["values"] = values
        controls.append(control)

    devices = [{k: v for k, v in d.items() if k != "instrumentId"}
               for d in project.get("devices", [])]
    preset = {
        "version": 2,
        "name": project.get("name", ""),
        "projectId": project.get("id", ""),
    }
    if mini:
        preset["targetDevice"] = "mini"
    preset.update({
        "pages": [page_entry(p["id"], p) for p in project.get("pages", [])],
        "groups": groups,
        "devices": devices,
        "overlays": overlays,
        "controls": controls,
    })
    return preset


UPPER = [False]


def case(name):
    """Older projects (no presetVersion: e.g. Acid Machine 0.9.3.1) come out of
    the editor's mk2 download with control and group names upper-cased; newer
    ones keep the names as written (Euclidean's "Auto Reset")."""
    return name.upper() if UPPER[0] else name


LAYOUTS = ("auto", "mk2", "mini")


def convert(project, layout_name=None):
    """The preset of the project's layout layout_name ("mk2", "mini"; None or
    "auto": the mk2 one when it has controls, else the mini one)"""
    UPPER[0] = "presetVersion" not in project
    if not project.get("layouts") or project.get("schemaVersion") == 2:
        return convert_v2(project)
    layouts = {l["targetDevice"]: l for l in project.get("layouts", [])}
    if layout_name in (None, "auto"):
        layout_name = "mk2" if layouts.get("mk2", {}).get("slots") else "mini"
    layout = layouts.get(layout_name)
    if not layout or not layout.get("slots"):
        raise SystemExit("the project has no %s layout with controls" % layout_name)
    place = mk2_place if layout_name == "mk2" else mini_place
    tiles = {t["id"]: t for t in project.get("tiles", [])}

    overlays = []
    overlay_ids = {}

    def overlay_for(items):
        key = json.dumps(items, sort_keys=True)
        if key not in overlay_ids:
            overlay_ids[key] = len(overlays) + 1
            overlays.append({"id": len(overlays) + 1, "items": items})
        return overlay_ids[key]

    controls, groups = [], []
    for slot in sorted(layout["slots"], key=lambda s: s["id"]):
        ref = slot.get("tile", {})
        tile = tiles.get(ref.get("tileId"), ref) if ref.get("type") == "ref" else ref
        if not tile or "reference" not in tile:
            continue
        kind = tile.get("type")
        placed = place(slot["id"], tile, kind)
        if placed is None:
            continue
        page, bounds, cell = placed
        # a tile resized by hand carries its own bounds (in the layout's
        # coordinates)
        own = (tile.get("placement") or {}).get("bounds")
        if own and len(own) == 4:
            if layout_name == "mini":
                own = [round(own[0] * 1024 / 800), round(own[1] * 565 / 440),
                       round(own[2] * 1024 / 800), round(own[3] * 565 / 440)]
            bounds = list(own)
        if kind == "label":
            groups.append({"id": tile["reference"], "pageId": page,
                           "name": case(tile.get("name", "")), "color": tile.get("color", "FFFFFF"),
                           "bounds": bounds})
            continue
        control = {"id": tile["reference"]}
        for key, value in tile.items():
            if key not in SKIP_KEYS:
                control[key] = value
        if isinstance(control.get("name"), str):
            control["name"] = case(control["name"])
        control.setdefault("color", "FFFFFF")
        control["bounds"] = bounds
        control["pageId"] = page
        if layout_name == "mk2":
            row, column = cell
            control["controlSetId"] = row // 2 + 1
            pot = 6 * (row % 2) + column + 1
        else:
            control["controlSetId"] = 1
            pot = mini_pot(cell)
        if "inputs" not in tile and control.get("values"):
            control["inputs"] = [{"potId": pot, "valueId": tile.get("primaryValue") or "value"}]
        values = []
        for value in control.get("values", []):
            value = dict(value)
            items = value.pop("textValues", None)
            if items:
                value["overlayId"] = overlay_for(items)
            values.append(value)
        if values:
            control["values"] = values
        for event in control.get("events", []):
            event.pop("mode", None)
        controls.append(control)

    pages = [page_entry(int(k), v)
             for k, v in sorted(layout.get("pages", {}).items(), key=lambda kv: int(kv[0]))]
    devices = [{k: v for k, v in d.items() if k != "instrumentId"}
               for d in project.get("devices", [])]
    return {
        "version": 3,
        "name": project.get("name", ""),
        "projectId": project.get("id", ""),
        "targetDevice": "mk2" if layout_name == "mk2" else "mini",
        "pages": pages,
        "groups": groups,
        "devices": devices,
        "overlays": overlays,
        "controls": controls,
    }


def compare(ours, theirs):
    """Differences in what the firmware reads, by control id."""
    problems = []
    for what in ("pages", "devices"):
        if ours[what] != theirs[what]:
            problems.append("%s differ: %s / %s" % (what, ours[what], theirs[what]))
    tc = {c["id"]: c for c in theirs["controls"]}
    oc = {c["id"]: c for c in ours["controls"]}
    if set(tc) != set(oc):
        problems.append("controls: only ours %s, only theirs %s"
                        % (sorted(set(oc) - set(tc))[:10], sorted(set(tc) - set(oc))[:10]))
    to = {o["id"]: o["items"] for o in theirs.get("overlays", [])}
    oo = {o["id"]: o["items"] for o in ours.get("overlays", [])}
    for cid in sorted(set(tc) & set(oc)):
        a, b = oc[cid], tc[cid]
        for key in ("type", "bounds", "pageId", "controlSetId", "inputs", "name", "color"):
            if a.get(key) != b.get(key):
                problems.append("control %d %s: %s / %s" % (cid, key, a.get(key), b.get(key)))
        for va, vb in zip(a.get("values", []), b.get("values", [])):
            ia = oo.get(va.get("overlayId"))
            ib = to.get(vb.get("overlayId"))
            if ia != ib:
                problems.append("control %d overlay items differ" % cid)
    tg = {g["id"]: g for g in theirs.get("groups", [])}
    og = {g["id"]: g for g in ours.get("groups", [])}
    for gid in sorted(set(tg) | set(og)):
        if gid not in tg or gid not in og:
            problems.append("group %d only in %s" % (gid, "ours" if gid in og else "theirs"))
        elif og[gid].get("name") != tg[gid].get("name"):
            problems.append("group %d name: %s / %s" % (gid, og[gid].get("name"), tg[gid].get("name")))
        elif og[gid]["bounds"] != tg[gid]["bounds"] or og[gid]["pageId"] != tg[gid]["pageId"]:
            problems.append("group %d: %s p%s / %s p%s" % (gid, og[gid]["bounds"], og[gid]["pageId"],
                                                          tg[gid]["bounds"], tg[gid]["pageId"]))
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("project")
    parser.add_argument("-o", "--output")
    parser.add_argument("--layout", choices=LAYOUTS, default="auto")
    parser.add_argument("--compare", help="the editor's own mk2 preset download")
    args = parser.parse_args()
    project = json.loads(Path(args.project).read_text(encoding="utf-8"))
    preset = convert(project, args.layout)
    if args.compare:
        problems = compare(preset, json.loads(Path(args.compare).read_text(encoding="utf-8")))
        for p in problems[:40]:
            print("  " + p)
        print("%s: %d differences from %s" % (args.project, len(problems), args.compare))
        return 1 if problems else 0
    output = Path(args.output) if args.output else Path(args.project).with_suffix(".epr")
    output.write_text(json.dumps(preset, separators=(",", ":")), encoding="utf-8")
    print("%s: %d controls, %d groups, %d overlays, %d pages -> %s"
          % (args.project, len(preset["controls"]), len(preset["groups"]),
             len(preset["overlays"]), len(preset["pages"]), output), file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
