#!/usr/bin/env python3
"""presetfiles_test.py - the card's files the core writes for a preset or a
state (host/linux/presetfiles.cpp, through build/presetfiles) compared byte
for byte with what the Python tools write (tools/load_preset.py with
tools/eproj_convert.py, tools/state_tool.py restore):

- loads: every .epr and .eproj in data/ (or $ANTON_DATA), in
  tests/fixtures and in presets/ (the shipped ones), each into a fresh card and into one with a stale script
  and an EEPROM in the slot; an explicit --lua, a script with CRLF and CR
  line ends and a BOM; synthetic projects for the converter's corners (the
  older format with stale bounds, the mini layout, hand-placed bounds,
  shared lists, upper-cased names, page numbers as text, detail pages, floats; the
  Mini's: explicit pots, vspan, context buttons, the older format's Mini
  projects); each project with both layouts also as --layout mk2 and mini
  (Euclidean, HARP, CARTESIAN with data/; the shipped presets, each of them
  dual), the synthetic ones with every --layout;
- states: for every preset a state as "state get" writes it (the preset
  file's own text as "epr", or as a string; Lua, data, performance and
  values; files removed by null), into a slot (--slot) and as a whole
  (several presets, flags); JSON's corners (floats of every form, big
  integers, -0, NaN and Infinity, escapes, astral characters, lone
  surrogates, duplicate keys, deep nesting);
- refusals: both refuse (exit 1) the same inputs (not JSON, not UTF-8, a
  wrong version, a slot out of range, ...); the C++ side then writes
  nothing.

The cards (every file and directory), stdout and the success line on
stderr must be identical. Needs python3 (the reference) and
build/presetfiles; tests/presetfiles_test.sh skips (77) without python3.

    tests/presetfiles_test.py [--tool build/presetfiles] [--keep]
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
DATA = Path(os.environ.get("ANTON_DATA", REPO / "data"))

failures = []
counts = {"ok": 0}


def check(condition, message):
    if condition:
        counts["ok"] += 1
    else:
        print("FAIL " + message, flush=True)
        failures.append(message)
    return condition


def snapshot(root):
    """{relative path: bytes, or None for a directory}"""
    out = {}
    root = Path(root)
    if not root.exists():
        return out
    for dirpath, dirnames, filenames in os.walk(root):
        for name in dirnames:
            out[str((Path(dirpath) / name).relative_to(root)) + "/"] = None
        for name in filenames:
            path = Path(dirpath) / name
            out[str(path.relative_to(root))] = path.read_bytes()
    return out


def describe_difference(a, b):
    lines = []
    for key in sorted(set(a) | set(b)):
        if key not in a:
            lines.append("only C++: %s" % key)
        elif key not in b:
            lines.append("only Python: %s" % key)
        elif a[key] != b[key]:
            x, y = a[key], b[key]
            at = next((i for i in range(min(len(x), len(y))) if x[i] != y[i]), min(len(x), len(y)))
            lines.append("%s differs at byte %d (%d / %d bytes): python %r / c++ %r"
                         % (key, at, len(x), len(y), x[max(0, at - 30):at + 30],
                            y[max(0, at - 30):at + 30]))
    return "; ".join(lines[:4])


class Pair:
    """Two work directories, one per implementation, set up alike."""

    def __init__(self, work, name):
        self.root = work / name
        self.py = self.root / "python"
        self.cc = self.root / "cpp"
        for d in (self.py, self.cc):
            d.mkdir(parents=True, exist_ok=True)

    def each(self, setup):
        for d in (self.py, self.cc):
            setup(d)


def run(command):
    result = subprocess.run(command, capture_output=True)
    return result.returncode, result.stdout, result.stderr


def compare(label, pair, python_command, cpp_command, expect_ok=None):
    """Runs both (their {} replaced by each side's directory) and compares."""
    before = snapshot(pair.cc)
    sp, op, ep = run([str(part).replace("{}", str(pair.py)) for part in python_command])
    sc, oc, ec = run([str(part).replace("{}", str(pair.cc)) for part in cpp_command])
    a, b = snapshot(pair.py), snapshot(pair.cc)
    okp, okc = sp == 0, sc == 0
    if not check(okp == okc, "%s: python exit %d, C++ exit %d (python: %s / C++: %s)"
                 % (label, sp, sc, ep.decode(errors="replace").strip()[-300:],
                    ec.decode(errors="replace").strip()[-300:])):
        return False
    if expect_ok is not None:
        check(okp == expect_ok, "%s: %s expected, both %s (%s)" % (
            label, "success" if expect_ok else "a refusal", "succeeded" if okp else "refused",
            ec.decode(errors="replace").strip()[-200:]))
    if not okp:
        # the tool may leave files written before it raised; the C++ side
        # writes nothing when it refuses
        check(b == before, "%s: refused, and the C++ side wrote nothing: %s"
              % (label, describe_difference(before, b)))
        check(ec.startswith(b"load: ") or ec.startswith(b"state: "),
              "%s: the complaint in the tool's form: %r" % (label, ec[:200]))
        return True
    check(a == b, "%s: the same files: %s" % (label, describe_difference(a, b)))
    check(op == oc, "%s: the same stdout: %r / %r" % (label, op, oc))
    norm_p = ep.replace(str(pair.py).encode(), b"DIR")
    norm_c = ec.replace(str(pair.cc).encode(), b"DIR")
    check(norm_p == norm_c, "%s: the same stderr: %r / %r" % (label, norm_p, norm_c))
    return a == b


def presets():
    found = []
    for base in (DATA, HERE / "fixtures", REPO / "presets"):
        if not base.exists():
            continue
        base = base.resolve()
        for dirpath, dirnames, filenames in os.walk(base):
            # data/ has a symlink to itself: os.walk does not follow links
            for name in sorted(filenames):
                if name.endswith(".epr") or name.endswith(".eproj"):
                    found.append(Path(dirpath) / name)
    return sorted(set(found))


# --- loads ---

def load_commands(tool, preset, slot, extra=()):
    py = [sys.executable, "-I", str(REPO / "tools" / "load_preset.py"), str(preset),
          "--card", "{}/card", "--slot", str(slot)] + list(extra)
    cc = [str(tool), "load", str(preset), "--card", "{}/card", "--slot", str(slot)] + list(extra)
    return py, cc


def test_loads(tool, work, files):
    print("-- loads: %d presets" % len(files))
    identical = 0
    for index, preset in enumerate(files):
        name = "load-%03d" % index
        pair = Pair(work, name)
        py, cc = load_commands(tool, preset, 3)
        same = compare("%s (fresh card)" % preset.name, pair, py, cc)

        # a card with a stale script in the slot and an EEPROM of junk
        pair2 = Pair(work, name + "-stale")

        def stale(d):
            (d / "card" / "ctrlv2").mkdir(parents=True, exist_ok=True)
            (d / "card" / "ctrlv2" / "p011.lua").write_text("-- stale\n")
            (d / "card" / "ctrlv2" / "p011.epr").write_text("{}")
            (d / "eeprom").write_bytes(bytes(range(200)) * 3)
        pair2.each(stale)
        py, cc = load_commands(tool, preset, 12, ["--eeprom", "{}/eeprom"])
        same = compare("%s (stale slot, EEPROM)" % preset.name, pair2, py, cc) and same
        identical += 1 if same else 0
        epr = pair.py / "card" / "ctrlv2" / "p002.epr"
        # a project with both layouts: each chosen (--layout)
        for layout in dual_layouts(preset):
            pair3 = Pair(work, name + "-" + layout)
            py, cc = load_commands(tool, preset, 3, ["--layout", layout])
            same = compare("%s (--layout %s)" % (preset.name, layout), pair3, py, cc,
                           expect_ok=True) and same
        if epr.exists():
            yield preset, epr
    print("   %d of %d presets: identical cards" % (identical, len(files)))


# the shipped presets (presets/, tools/make_presets.py) with an mk2 and a
# Mini layout
DUAL_SHIPPED = {"Step_Seq", "Euclid_Drums", "Basic_LFO", "Dual_LFO", "Envelope", "Steps",
                "Random"}


def dual_layouts(preset):
    """mk2 and mini for a project with both layouts' slots"""
    if preset.suffix != ".eproj":
        return []
    try:
        project = json.loads(preset.read_text(encoding="utf-8"))
        names = {l.get("targetDevice") for l in project.get("layouts", []) if l.get("slots")}
    except (ValueError, AttributeError, TypeError):
        return []
    return ["mk2", "mini"] if {"mk2", "mini"} <= names else []


def test_load_corners(tool, work):
    print("-- loads: scripts, refusals, the converter's corners")
    corners = work / "corners"
    corners.mkdir()
    epr = {"version": 2, "name": "corner", "controls": [], "pages": []}
    (corners / "plain.epr").write_text(json.dumps(epr, indent=2, ensure_ascii=False))
    (corners / "plain.lua").write_bytes(b"\xef\xbb\xbf-- bom\r\nprint('crlf')\r\nprint('cr')\rx = 1\n")
    (corners / "explicit.lua").write_text("print('explicit é')\n")
    (corners / "empty.epr").write_text(json.dumps(epr))
    (corners / "empty.lua").write_text("")
    cases = [
        ("an .epr with its CRLF/CR/BOM script", corners / "plain.epr", [], True),
        ("an explicit --lua", corners / "plain.epr", ["--lua", str(corners / "explicit.lua")], True),
        ("an empty script", corners / "empty.epr", [], True),
        ("a missing --lua", corners / "plain.epr", ["--lua", str(corners / "nope.lua")], False),
        ("a missing preset", corners / "nope.epr", [], False),
    ]
    refusals = {
        "notjson.epr": b"{ this is not json",
        "trailing.epr": b'{"version": 2, "controls": [],}',
        "version1.epr": b'{"version": 1, "controls": []}',
        "versionstr.epr": b'{"version": "2", "controls": []}',
        "versiontrue.epr": b'{"version": true, "controls": []}',
        "controls.epr": b'{"version": 3, "controls": {}}',
        "pages.epr": b'{"version": 3, "pages": 5}',
        "list.epr": b"[1, 2]",
        "latin1.epr": b'{"version": 2, "name": "\xe9"}',
        "bom.epr": b'\xef\xbb\xbf{"version": 2}',
        "extra.epr": b'{"version": 2} {}',
        "nolayout.eproj": json.dumps({"schemaVersion": 3, "layouts": [{"targetDevice": "mk2"}],
                                      "tiles": []}).encode(),
        "notdict.eproj": b"[]",
    }
    for name, data in refusals.items():
        (corners / name).write_bytes(data)
        cases.append(("refused: " + name, corners / name, [], False))
    accepted = {
        "version20.epr": b'{"version": 2.0, "controls": []}',
        "dupkeys.epr": b'{"version": 1, "version": 3, "controls": []}',
        "nan.epr": b'{"version": 3, "x": NaN, "y": -Infinity}',
        "noext": b'{"version": 3}',
    }
    for name, data in accepted.items():
        (corners / name).write_bytes(data)
        cases.append(("accepted: " + name, corners / name, [], True))
    for slot in ("0", "73"):
        cases.append(("slot " + slot, corners / "plain.epr", ["--slot-override", slot], False))
    for index, (label, preset, extra, ok) in enumerate(cases):
        slot = 5
        if extra and extra[0] == "--slot-override":
            slot, extra = int(extra[1]), []
        pair = Pair(work, "corner-%02d" % index)
        py, cc = load_commands(tool, preset, slot, extra)
        compare(label, pair, py, cc, expect_ok=ok)

    for index, (label, project) in enumerate(synthetic_projects()):
        path = corners / ("synthetic-%02d.eproj" % index)
        path.write_text(json.dumps(project, ensure_ascii=index % 2 == 0))
        pair = Pair(work, "synthetic-%02d" % index)
        py, cc = load_commands(tool, path, 1)
        compare("synthetic project: " + label, pair, py, cc, expect_ok=True)
        # also as an .epr-named file detected by its keys
        renamed = corners / ("synthetic-%02d.json" % index)
        shutil.copy(path, renamed)
        pair = Pair(work, "synthetic-%02d-detected" % index)
        py, cc = load_commands(tool, renamed, 1)
        compare("synthetic project (detected): " + label, pair, py, cc, expect_ok=True)
        # each layout asked for (refused alike where the project has none)
        for layout in ("auto", "mk2", "mini"):
            pair = Pair(work, "synthetic-%02d-%s" % (index, layout))
            py, cc = load_commands(tool, path, 1, ["--layout", layout])
            compare("synthetic project (--layout %s): %s" % (layout, label), pair, py, cc)


def synthetic_projects():
    value = {"id": "value", "min": 0.5, "max": 1e3, "defaultValue": -0.0,
             "textValues": [{"index": 0, "label": "Ünïcødé"}, {"index": 1, "label": "\U0001f3b9"}]}
    other = {"id": "value", "message": {"type": "cc7", "parameterNumber": 7, "deviceId": 1},
             "textValues": [{"index": 0, "label": "Ünïcødé"}, {"index": 1, "label": "\U0001f3b9"}]}
    tiles = [
        {"id": "t1", "reference": 1, "type": "fader", "name": "straße é", "values": [value],
         "events": [{"mode": "x", "event": "onChange"}], "color": "FF0000"},
        {"id": "t2", "reference": 2, "type": "list", "name": "Second", "span": 2, "vspan": 1,
         "values": [other], "primaryValue": "value"},
        {"id": "t3", "reference": 3, "type": "label", "name": "Group ñ", "span": "3"},
        {"id": "t4", "reference": 4, "type": "pad", "name": 5, "values": [],
         "placement": {"bounds": [10, 20.5, 30, 40]}},
        {"id": "t5", "reference": 5, "type": "fader", "inputs": [{"potId": 3, "valueId": "v"}],
         "values": [{"id": "v"}], "importOrder": 3, "deviceId": 1},
        {"id": 6, "reference": 6, "type": "fader", "values": [{"id": "value"}]},
    ]
    mk2_slots = [{"id": 6, "tile": {"type": "ref", "tileId": "t1"}},
                 {"id": 0, "tile": {"type": "ref", "tileId": "t3"}},
                 {"id": 79, "tile": {"type": "ref", "tileId": "t2"}},
                 {"id": 13, "tile": {"type": "ref", "tileId": "t4"}},
                 {"id": 1, "tile": {"type": "ref", "tileId": "t1"}},  # a label band: skipped
                 {"id": 20, "tile": {"type": "ref", "tileId": "t5"}},
                 {"id": 21, "tile": {"type": "ref", "tileId": 6.0}},
                 {"id": 22, "tile": {"reference": 9, "type": "fader", "name": "inline"}},
                 {"id": 23, "tile": {"type": "ref", "tileId": "missing"}}]
    # detail pages (an Anton extension): "detail" passed through when truthy
    pages = {"10": {"name": "Ten", "detail": False}, "2": {"name": "Two", "detail": True},
             " 3": {"detail": 1}, "4": {"name": "Four", "detail": ""}}
    devices = [{"id": 1, "name": "D", "port": 1, "channel": 1, "instrumentId": "x"}]
    yield "mk2 layout, newer names", {
        "schemaVersion": 3, "presetVersion": "1", "name": "Synth é", "id": "abc",
        "devices": devices, "tiles": tiles,
        "layouts": [{"targetDevice": "mk2", "slots": mk2_slots, "pages": pages},
                    {"targetDevice": "mini", "slots": []}]}
    yield "mk2 layout, older names upper-cased", {
        "schemaVersion": 3, "name": "Old", "devices": devices, "tiles": tiles,
        "layouts": [{"targetDevice": "mk2", "slots": mk2_slots, "pages": pages}]}
    mini_slots = [{"id": 4, "tile": {"type": "ref", "tileId": "t1"}},
                  {"id": 0, "tile": {"type": "ref", "tileId": "t3"}},
                  {"id": 21, "tile": {"type": "ref", "tileId": "t5"}},
                  {"id": 30, "tile": {"type": "ref", "tileId": "t4"}},
                  {"id": 13, "tile": {"type": "ref", "tileId": "t2"}}]
    yield "mini layout", {
        "schemaVersion": 3, "presetVersion": "2", "name": "Mini", "tiles": tiles,
        "layouts": [{"targetDevice": "mk2", "slots": []},
                    {"targetDevice": "mini", "slots": mini_slots, "pages": {"1": {"name": "P"}}}]}
    old_tiles = [
        {"reference": 1, "slotId": 7, "type": "fader", "name": "a", "values": [value],
         "bounds": [20, 28, 146, 56], "controlSetId": 3, "inputs": [{"potId": 9}]},
        {"reference": 2, "slotId": 8, "type": "fader", "name": "b", "values": [other],
         "bounds": [1, 2, 3, 4], "controlSetId": 3, "inputs": [{"potId": 9}], "categoryId": 4},
        {"reference": 3, "slotId": 0, "type": "label", "name": "grp", "color": "00FF00"},
        {"reference": 4, "slotId": None, "type": "fader"},
        {"slotId": 9, "type": "fader"},
        {"reference": 5, "slotId": 80.0 if False else 80, "type": "pad", "values": [{"id": "value"}]},
        {"reference": 6, "type": "pad"},
    ]
    yield "the older format (schemaVersion 2)", {
        "schemaVersion": 2, "name": "Older", "id": "old", "tiles": old_tiles,
        "pages": [{"id": 1, "name": "One", "detail": 0}, {"id": 2, "detail": True},
                  {"id": 3, "detail": "yes"}], "devices": devices,
        "layouts": [{"targetDevice": "mk2", "slots": [{"id": 1}]}]}
    # the Mini's corners: explicit pots of both rows and the buttons, a
    # control spanning both rows, labels spanning rows, a control in a label
    # band (skipped), buttons with and without their own inputs, a second
    # page; and an mk2 layout too
    mini_tiles = tiles + [
        {"id": "m1", "reference": 11, "type": "fader", "name": "lower", "values": [{"id": "value"}],
         "inputs": [{"potId": 7, "valueId": "value"}]},
        {"id": "m2", "reference": 12, "type": "custom", "name": "tall", "span": 2, "vspan": 1,
         "values": [{"id": "a"}, {"id": "b"}],
         "inputs": [{"potId": 3, "valueId": "a"}, {"potId": 8, "valueId": "b"}]},
        {"id": "m3", "reference": 13, "type": "label", "name": "frame", "span": 2, "vspan": 1},
        {"id": "m4", "reference": 14, "type": "pad", "name": "button", "values": [{"id": "value"}],
         "inputs": [{"potId": 11, "valueId": "value"}]},
        {"id": "m5", "reference": 15, "type": "pad", "name": "plain", "values": [{"id": "value"}]},
        {"id": "m6", "reference": 16, "type": "label", "name": "over buttons", "span": 4},
        {"id": "m7", "reference": 17, "type": "fader", "name": "in a label band",
         "values": [{"id": "value"}]},
        {"id": "m8", "reference": 18, "type": "fader", "name": "page two",
         "values": [{"id": "value"}]},
    ]
    mini_slots2 = [{"id": 0, "tile": {"type": "ref", "tileId": "m3"}},
                   {"id": 4, "tile": {"type": "ref", "tileId": "t1"}},
                   {"id": 6, "tile": {"type": "ref", "tileId": "m2"}},
                   {"id": 8, "tile": {"type": "ref", "tileId": "m7"}},
                   {"id": 13, "tile": {"type": "ref", "tileId": "m1"}},
                   {"id": 15, "tile": {"type": "ref", "tileId": "t4"}},
                   {"id": 16, "tile": {"type": "ref", "tileId": "m6"}},
                   {"id": 20, "tile": {"type": "ref", "tileId": "m5"}},
                   {"id": 22, "tile": {"type": "ref", "tileId": "m4"}},
                   {"id": 23, "tile": {"type": "ref", "tileId": "t2"}},
                   {"id": 39, "tile": {"type": "ref", "tileId": "m8"}}]
    yield "mini layout: pots, vspan, buttons, and an mk2 one", {
        "schemaVersion": 3, "presetVersion": "2", "name": "Mini 2", "tiles": mini_tiles,
        "devices": devices,
        "layouts": [{"targetDevice": "mini", "slots": mini_slots2,
                     "pages": {"1": {"name": "P"}, "2": {"name": "Q"}}},
                    {"targetDevice": "mk2", "slots": mk2_slots, "pages": pages}]}
    mini_old = [
        {"reference": 1, "slotId": 4, "type": "fader", "name": "a", "values": [value]},
        {"reference": 2, "slotId": 13, "type": "fader", "name": "b", "values": [other],
         "bounds": [216, 198, 175, 122], "controlSetId": 2, "inputs": [{"potId": 6}]},
        {"reference": 3, "slotId": 14, "type": "fader", "name": "stale", "values": [other],
         "bounds": [1, 2, 3, 4], "controlSetId": 2, "inputs": [{"potId": 1}]},
        {"reference": 4, "slotId": 8, "type": "label", "name": "frame", "span": 2, "vspan": 1},
        {"reference": 5, "slotId": 9, "type": "fader", "name": "label band", "values": [value]},
        {"reference": 6, "slotId": 21, "type": "pad", "name": "button", "values": [{"id": "value"}]},
        {"reference": 7, "slotId": 30, "type": "pad", "name": "page 2", "values": [{"id": "value"}]},
    ]
    yield "the older format, a Mini project (tagetDevice)", {
        "schemaVersion": 2, "name": "Mixed", "id": "mx", "targetDevice": "mk2", "tiles": mini_old,
        "pages": [{"id": 1, "name": "One"}, {"id": 2, "name": "Two"}], "devices": devices,
        "layout": {"tagetDevice": "mini", "tiles": [], "pages": []}}
    yield "the older format, a Mini project (its own targetDevice)", {
        "schemaVersion": 2, "name": "Mixed", "targetDevice": "mini", "tiles": mini_old,
        "layout": {"tiles": []}}
    yield "the older format, an mk2 layout in a Mini project", {
        "schemaVersion": 2, "name": "Mixed", "targetDevice": "mini", "tiles": mini_old,
        "layout": {"targetDevice": "mk2"}}
    yield "no layouts at all", {
        "schemaVersion": 3, "presetVersion": "x", "tiles": old_tiles, "lua": "print('x')\r\n"}


# --- states ---

def restore_commands(tool, state, slot=None):
    extra = ["--slot", str(slot)] if slot is not None else []
    py = [sys.executable, "-I", str(REPO / "tools" / "state_tool.py"), "restore", str(state),
          "--card", "{}/card"] + extra
    cc = [str(tool), "restore", str(state), "--card", "{}/card"] + extra
    return py, cc


def state_text(entries, foreground):
    """A state as state.cpp writes it: each preset's epr given as raw text
    (a file's own JSON) or as a value"""
    parts = []
    for e in entries:
        fields = []
        for key, value in e.items():
            if key == "epr_raw":
                fields.append('"epr":' + value)
            else:
                fields.append(json.dumps(key) + ":" + json.dumps(value, ensure_ascii=False))
        parts.append("{" + ",".join(fields) + "}")
    return ('{"format":"electra-state","version":1,"foreground":%d,"presets":[%s]}'
            % (foreground, ",".join(parts)))


VALUES = {"version": 1, "projectId": "pé", "parameters": [
    {"deviceId": 1, "messageType": 1, "parameterNumber": 7, "midiValue": 64},
    {"deviceId": 1, "messageType": 11, "parameterNumber": 1000, "midiValue": 16383}]}


def test_states(tool, work, staged):
    print("-- states: %d presets" % len(staged))
    states = work / "states"
    states.mkdir()
    for index, (preset, epr) in enumerate(staged):
        raw = epr.read_text(encoding="utf-8")
        lua_path = epr.with_suffix(".lua")
        lua = lua_path.read_text(encoding="utf-8") if lua_path.exists() else None
        source_raw = preset.read_text(encoding="utf-8")
        variants = [
            ("staged epr as object", [dict(slot=4, bank=1, bankSlot=4, name="n", foreground=True,
                                            pinned=True, suspended=False, epr_raw=raw, lua=lua,
                                            data='{"a":1.5,"b":"ü"}',
                                            performance={"version": 1, "x": 0.25},
                                            values=VALUES)], 4, 9),
            ("source file as object", [dict(slot=4, epr_raw=source_raw, lua=lua, data=None,
                                             performance=None, values=None)], 4, 1),
            ("epr as a string", [dict(slot=4, foreground=False, epr=raw, lua=None,
                                      data="persisted ☃", values=json.dumps(VALUES))], 0, 72),
            ("several presets", [dict(slot=9, epr_raw=raw, lua=lua, pinned=True),
                                 dict(slot=2, epr_raw=source_raw, foreground=1, suspended=True),
                                 dict(slot=72, epr=raw, values=VALUES, pinned=0)], 2, None),
        ]
        if not source_raw.lstrip().startswith("{"):
            variants = [v for v in variants if "source" not in v[0]]
        for vindex, (label, entries, foreground, slot) in enumerate(variants):
            path = states / ("state-%03d-%d.json" % (index, vindex))
            path.write_text(state_text(entries, foreground), encoding="utf-8")
            pair = Pair(work, "state-%03d-%d" % (index, vindex))

            def prior(d):
                c = d / "card" / "ctrlv2"
                (c / "host").mkdir(parents=True, exist_ok=True)
                for n in ("p003.lua", "p003.json", "p003.prf", "p071.lua", "p008.json"):
                    (c / n).write_text("old")
                (c / "host" / "restore-p003.map").write_text("old")
            pair.each(prior)
            py, cc = restore_commands(tool, path, slot)
            compare("%s: %s" % (preset.name, label), pair, py, cc, expect_ok=True)


def test_state_corners(tool, work):
    print("-- states: JSON's corners and refusals")
    d = work / "state-corners"
    d.mkdir()
    numbers = ("[0.1, 1e-7, 1e-5, 0.0001, 1e16, 1e15, 123456789012345680000.0, 1e22, 1E5, 2.50, "
               "-0, -0.0, 5e-324, 1.7976931348623157e308, 1e400, -1e400, 1e-400, NaN, Infinity, "
               "-Infinity, 123456789012345678901234567890, -98765432109876543210, 3.141592653589793,"
               " 100.0, 1.5e300, 2.2250738585072014e-308, 0.30000000000000004, 9007199254740993, "
               "9007199254740993.0, 1.0e0, 0e0, 0.000001, 1234567890123456.7, 12345678901234567.0]")
    strings = (r'["\u0000\u001f\u007f\b\f\n\r\t\/\"\\", "🎹", "\ud800", "\udc00x", '
               r'"\ud800A", "raw é ✓ 🎹 ' + "\x7f" + r'", "😀", "é"]')
    deep = "[" * 200 + "]" * 200
    epr = ('{"version":3,"numbers":%s,"strings":%s,"deep":%s,"dup":1,"dup":{"b":2,"a":[]},'
           '"empty":{},"list":[[],{}],"t":true,"f":false,"n":null}' % (numbers, strings, deep))
    good = {
        "corners": state_text([dict(slot=1, epr_raw=epr, performance={"z": [1.10, -2e-9]},
                                    values={"é": "🎹"})], 1),
        "lone surrogate in an epr string": state_text([dict(slot=1, epr='{"version":3,"s":"\\ud800"}')], 1),
        "empty presets": '{"format":"electra-state","version":1,"presets":[]}',
        "version 1.0, slot true": '{"format":"electra-state","version":1.0,"presets":'
                                  '[{"slot":true,"epr":{"version":3},"foreground":"yes"}]}',
        "whitespace": ' \r\n\t{ "format" : "electra-state" , "version" : 1 , "presets" : [ { "slot"'
                      ' : 3 , "epr" : { } , "lua" : "a\\r\\nb" } ] } \n',
    }
    bad = {
        "not json": "{",
        "a list": "[]",
        "format": '{"format":"other","version":1,"presets":[]}',
        "version 2": '{"format":"electra-state","version":2,"presets":[]}',
        "presets object": '{"format":"electra-state","version":1,"presets":{}}',
        "slot 0": '{"format":"electra-state","version":1,"presets":[{"slot":0,"epr":{}}]}',
        "slot 73": '{"format":"electra-state","version":1,"presets":[{"slot":73,"epr":{}}]}',
        "slot 2.0": '{"format":"electra-state","version":1,"presets":[{"slot":2.0,"epr":{}}]}',
        "slot huge": '{"format":"electra-state","version":1,"presets":[{"slot":1%s,"epr":{}}]}' % ("0" * 30),
        "slot twice": '{"format":"electra-state","version":1,"presets":[{"slot":2,"epr":{}},'
                      '{"slot":2,"epr":{}}]}',
        "epr not JSON": '{"format":"electra-state","version":1,"presets":[{"slot":2,"epr":"{"}]}',
        "epr a list": '{"format":"electra-state","version":1,"presets":[{"slot":2,"epr":"[]"}]}',
        "no epr": '{"format":"electra-state","version":1,"presets":[{"slot":2}]}',
        "lua a number": '{"format":"electra-state","version":1,"presets":[{"slot":2,"epr":{},"lua":1}]}',
        "values a list": '{"format":"electra-state","version":1,"presets":[{"slot":2,"epr":{},'
                         '"values":[]}]}',
        "lone surrogate in lua": '{"format":"electra-state","version":1,"presets":[{"slot":2,'
                                 '"epr":{},"lua":"\\ud800"}]}',
        "control character": '{"format":"electra-state","version":1,"presets":[],"x":"a\tb"}',
        "bad escape": '{"format":"electra-state","version":1,"presets":[],"x":"\\x"}',
        "bad unicode escape": '{"format":"electra-state","version":1,"presets":[],"x":"\\u12g4"}',
        "BOM": '﻿{"format":"electra-state","version":1,"presets":[]}',
    }
    for index, (label, text) in enumerate(list(good.items()) + list(bad.items())):
        path = d / ("corner-%02d.json" % index)
        path.write_text(text, encoding="utf-8")
        for slot in (None, 5):
            pair = Pair(work, "state-corner-%02d-%s" % (index, slot))
            py, cc = restore_commands(tool, path, slot)
            compare("state %s (--slot %s)" % (label, slot), pair, py, cc, expect_ok=label in good)
    # deeper than the C++ parser goes (256): refused there, whatever the
    # Python at hand does (before 3.12 it refuses at about 1000, later ones
    # go as deep as their stack)
    deep = d / "deep.json"
    deep.write_text('{"format":"electra-state","version":1,"x":%s,"presets":[]}'
                    % ("[" * 300 + "]" * 300))
    pair = Pair(work, "state-deep")
    _, cc = restore_commands(tool, deep, None)
    status, _, err = run([part.replace("{}", str(pair.cc)) for part in cc])
    check(status == 1 and b"recursion" in err and snapshot(pair.cc) == {},
          "state nested 300 deep: refused by the C++ side, nothing written (%r)" % err[-120:])
    (d / "latin1.json").write_bytes(b'{"format":"electra-state","version":1,"presets":[],"x":"\xe9"}')
    for label, path, slot, ok in (("not UTF-8", d / "latin1.json", None, False),
                                  ("a missing file", d / "nope.json", None, False),
                                  ("--slot 0", d / "corner-00.json", 0, False),
                                  ("--slot 73", d / "corner-00.json", 73, False)):
        pair = Pair(work, "state-misc-" + label.replace(" ", "-"))
        py, cc = restore_commands(tool, path, slot)
        compare("state " + label, pair, py, cc, expect_ok=ok)


def random_value(rng, depth=0):
    import struct
    kind = rng.randrange(9 if depth < 4 else 6)
    if kind == 0:
        # any double, from its bits (NaN and the infinities included)
        return struct.unpack("<d", rng.getrandbits(64).to_bytes(8, "little"))[0]
    if kind == 1:
        return rng.choice([rng.uniform(-1e6, 1e6), rng.random() * 10 ** rng.randrange(-30, 30),
                           float(rng.randrange(-10 ** 17, 10 ** 17)), rng.randrange(1, 9) / 10])
    if kind == 2:
        return rng.randrange(-10 ** rng.randrange(1, 40), 10 ** rng.randrange(1, 40))
    if kind == 3:
        alphabet = ("abc \"\\/\b\f\n\r\t\x00\x1f\x7f\x80\xe9\xff\u0100\u2603\ud7ff\ue000"
                    "\uffff\U0001f3b9\U0010ffff\ud800\udfff")
        return "".join(rng.choice(alphabet) for _ in range(rng.randrange(12)))
    if kind == 4:
        return rng.choice([True, False, None])
    if kind == 5:
        return rng.randrange(-5, 5)
    if kind == 6:
        return [random_value(rng, depth + 1) for _ in range(rng.randrange(5))]
    return {"k%d\u00e9" % rng.randrange(6): random_value(rng, depth + 1)
            for _ in range(rng.randrange(6))}


def test_random_states(tool, work, count=300):
    """json.dumps of random values (every double from its bits, big
    integers, strings of every kind of character): the same bytes"""
    import random
    print("-- states: %d random values" % count)
    rng = random.Random(20261203)
    d = work / "state-random"
    d.mkdir()
    for index in range(count):
        epr = {"version": 3, "x": [random_value(rng) for _ in range(4)],
               "y": {"a": random_value(rng), "b": random_value(rng)}}
        state = {"format": "electra-state", "version": 1, "presets": [
            {"slot": 1 + index % 72, "epr": epr, "performance": {"p": random_value(rng)} if rng.random() < 0.7 else None,
             "values": {"v": [random_value(rng) for _ in range(3)]}}]}
        path = d / ("random-%03d.json" % index)
        path.write_text(json.dumps(state), encoding="utf-8")  # ensure_ascii: lone surrogates fine
        pair = Pair(work, "state-random-%03d" % index)
        py, cc = restore_commands(tool, path, None)
        compare("random state %d" % index, pair, py, cc, expect_ok=True)
        shutil.rmtree(pair.root, ignore_errors=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--tool", default=str(REPO / "build" / "presetfiles"))
    parser.add_argument("--keep", action="store_true")
    args = parser.parse_args()
    tool = Path(args.tool).resolve()
    if not tool.exists():
        print("SKIP: no %s (cmake --build build --target presetfiles)" % tool)
        return 77
    work = Path(tempfile.mkdtemp(prefix="presetfiles-test-"))
    files = presets()
    if not any(str(f).startswith(str(DATA.resolve())) for f in files):
        print("note: no presets in %s (the fixtures only)" % DATA)
    shipped = {f.stem for f in files if REPO / "presets" in f.parents}
    dual = {f.stem for f in files if REPO / "presets" in f.parents and dual_layouts(f)}
    check(DUAL_SHIPPED <= shipped and DUAL_SHIPPED <= dual,
          "the shipped presets with both layouts (--layout mk2 and mini each below): %s of %s"
          % (sorted(dual), sorted(shipped)))
    staged = list(test_loads(tool, work, files))
    test_load_corners(tool, work)
    test_states(tool, work, staged)
    test_state_corners(tool, work)
    test_random_states(tool, work)
    if args.keep or failures:
        print("work directory kept: %s" % work)
    else:
        shutil.rmtree(work, ignore_errors=True)
    print("%d checks passed, %d failed" % (counts["ok"], len(failures)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
