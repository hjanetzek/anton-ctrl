#!/usr/bin/env python3
"""grid_fixtures_test.py - the test presets for zynthian's Grid layout and
their recorded page views (tests/fixtures/grid, README.md there):

- the presets are what tools/make_grid_presets.py makes;
- each preset loaded through libanton (tools/record_page_views.py's record,
  one runtime, no JACK): its page views the same as the recording beside it,
  byte for byte, so a firmware or converter change that alters a page view
  shows up here (re-record and review the difference:
  tests/fixtures/grid/README.md); no error logged while loading;
- the recordings still hold the corners they are for: Grid Test's empty
  rows (Setup's rows 3 and 5, Ends' 5 and 6, Main's 1 and 2 with only a
  hidden control, Tail's 1-5), its empty page, spans of 2 and 3 columns, the
  tall Lua widget, the groups (one over part of a row, frames over two
  rows, a label over an empty row), both pad modes, lists with their items,
  formatted texts; Grid Test Mini's 4 x 2 grid, its empty rows, a 2-wide and
  a tall cell, its context buttons, switch callbacks, its empty page;
- Grid Test's lane "Grid LFO" declared -1..1 (the native modulation);
- the presets shipped (presets/, tools/make_presets.py), each layout of
  each (mk2 and Mini): their page views the same as recorded in
  tests/fixtures/presets-pages (README.md there), so the Mini layouts stay
  as reviewed and the mk2 layouts as they were before the Mini's came;
  Step Seq's with step 3's pad held (the detail shown), each layout;
- with data/ (never committed): Acid Machine's setup page recorded with its
  rows 3 and 5 empty, as zynthian's bug report had them.

    tests/grid_fixtures_test.py [--lib build/libanton.so]
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
GRID = HERE / "fixtures" / "grid"
DATA = Path(os.environ.get("ANTON_DATA", REPO / "data"))
ACID = DATA / "Acid Machine v0.9.3.1.eproj"

sys.path.insert(0, str(REPO / "tools"))
import record_page_views as rec  # noqa: E402

# (preset, layout, recording)
FIXTURES = [
    ("Grid_Test.eproj", "auto", "grid-test-pages-native.json"),
    ("Grid_Test_Mini.eproj", "auto", "grid-test-mini-pages-native.json"),
]

# the presets shipped, each layout of each: (preset, layout, recording)
PRESET_PAGES = HERE / "fixtures" / "presets-pages"
PRESETS = [("Sequencer/Step_Seq.eproj", "step-seq"),
           ("Sequencer/Euclid_Drums.eproj", "euclid-drums"),
           ("Automation/Basic_LFO.eproj", "basic-lfo"), ("Automation/Dual_LFO.eproj", "dual-lfo"),
           ("Automation/Envelope.eproj", "envelope"), ("Automation/Steps.eproj", "steps"),
           ("Automation/Random.eproj", "random")]
PRESET_VIEWS = [(REPO / "presets" / preset, layout, "%s-%s-pages-native.json" % (name, layout))
                for preset, name in PRESETS for layout in ("mk2", "mini")]
# Step Seq with step 3's pad held (record_page_views.py --hold-step 3): the
# current page's view with the detail shown over it, and the detail page's
HELD_STEP = 3
PRESET_DETAILS = [(REPO / "presets" / "Sequencer" / "Step_Seq.eproj", layout,
                   "step-seq-%s-detail-native.json" % layout) for layout in ("mk2", "mini")]

failures = []


def check(condition, message):
    print("%s %s" % ("ok  " if condition else "FAIL", message), flush=True)
    if not condition:
        failures.append(message)
    return condition


def rows_used(view):
    """{row: [names]} of a view's shown controls (a tall one in each of its rows)"""
    rows = {}
    for c in view["controls"]:
        if c["visible"]:
            for r in range(c["cell"]["row"], c["cell"]["row"] + c["span"]["rows"]):
                rows.setdefault(r, []).append(c["name"])
    return rows


def by_name(view):
    return {c["name"]: c for c in view["controls"]}


def check_grid_test(views):
    names = [v["page"]["name"] for v in views]
    check(names == ["Main", "Ends", "Setup", "Empty", "Tail"], "Grid Test's pages: %s" % names)
    if len(views) != 5:
        return
    main, ends, setup, empty, tail = views
    check(all(v["grid"] == {"columns": 6, "rows": 6, "device": "mk2"} and v["buttons"] == []
              for v in views), "the mk2's 6 x 6 grid, no buttons")
    used = {v["page"]["name"]: sorted(rows_used(v)) for v in views}
    check(used == {"Main": [3, 4, 5, 6], "Ends": [1, 2, 3, 4], "Setup": [1, 2, 4, 6],
                   "Empty": [], "Tail": [6]},
          "rows with shown controls (Setup's 3 and 5 empty, Ends' 5 and 6, Main's 1 and 2, "
          "Tail's 1-5, the empty page): %s" % used)
    check(empty["controls"] == [] and empty["groups"] == [], "Empty: no controls, no groups")
    m = by_name(main)
    hidden = m.get("Hidden", {})
    check(not hidden.get("visible", True) and hidden.get("cell") == {"row": 1, "column": 1}
          and hidden.get("controlSetId") == 1,
          "Main: the only control of control set 1 is hidden (screen 0 is on row 3)")
    check(main["controlSetId"] == 1 and all(k["controlId"] is None for k in main["knobs"]),
          "Main: control set 1 shown first, no knob on it")
    spans = {n: (c["cell"]["row"], c["cell"]["column"], c["span"]["columns"], c["span"]["rows"])
             for n, c in m.items()}
    check(spans.get("Wide") == (3, 2, 2, 1) and spans.get("Sweep") == (4, 3, 3, 1)
          and spans.get("Scope") == (3, 6, 1, 2),
          "Main: Wide over 2 columns, Sweep over 3, Scope 2 rows tall: %s" % spans)
    scope = m.get("Scope", {})
    check(scope.get("type") == "custom" and scope.get("custom") and scope.get("hasPaint"),
          "Main: Scope a Lua widget (custom, hasPaint)")
    check((m["Trigger"]["type"], m["Trigger"]["mode"], m["Hold"]["mode"],
           m["Hold"]["values"][0]["value"]) == ("pad", "momentary", "toggle", 1),
          "Main: Trigger a momentary pad, Hold a toggle pad (on)")
    wave = m["Wave"]["values"][0]
    check(m["Wave"]["type"] == "list" and [i["label"] for i in wave.get("items", [])]
          == ["Sine", "Triangle", "Saw", "Square"] and wave["text"] == "Saw",
          "Main: Wave a list (overlay items), Saw")
    texts = {n: m[n]["values"][0]["text"] for n in ("Tune", "Rate", "Depth")}
    check(texts == {"Tune": "+7 st", "Rate": "2.0 Hz", "Depth": "-50%"},
          "Main: Lua formatters' texts: %s" % texts)
    groups = {v["page"]["name"]: {g["name"]: (g["cell"]["row"], g["cell"]["column"],
                                              g["span"]["columns"], g["span"]["rows"])
                                  for g in v["groups"]} for v in views}
    check(groups["Main"] == {"Voice": (3, 2, 4, 1), "Widget": (3, 6, 1, 1),
                             "Sweep": (4, 3, 3, 1), "Lane": (5, 1, 3, 2)},
          "Main's groups (Lane a frame over rows 5 and 6): %s" % groups["Main"])
    check(groups["Ends"] == {"Part": (1, 3, 2, 1), "Two rows": (2, 1, 4, 2)},
          "Ends' groups (Part over part of row 1, a frame over rows 2 and 3): %s"
          % groups["Ends"])
    check(groups["Setup"].get("Gap") == (3, 1, 6, 1), "Setup: a label over the empty row 3")


def check_grid_test_mini(views):
    names = [v["page"]["name"] for v in views]
    check(names == ["Main", "Upper", "Lower", "Empty"], "Grid Test Mini's pages: %s" % names)
    if len(views) != 4:
        return
    main, upper, lower, empty = views
    check(all(v["grid"] == {"columns": 4, "rows": 2, "device": "mini"} for v in views),
          "the Mini's 4 x 2 grid")
    used = {v["page"]["name"]: sorted(rows_used(v)) for v in views}
    check(used == {"Main": [1, 2, 3], "Upper": [1], "Lower": [2, 3], "Empty": []},
          "rows with shown controls (3: the context buttons): %s" % used)
    m = by_name(main)
    spans = {n: (c["cell"]["row"], c["cell"]["column"], c["span"]["columns"], c["span"]["rows"])
             for n, c in m.items()}
    check(spans.get("Wide") == (1, 1, 2, 1) and spans.get("Scope") == (1, 4, 1, 2),
          "Main: Wide over 2 columns, Scope both rows: %s" % spans)
    check([(b["slot"], b["controlId"], b["potId"]) for b in main["buttons"]]
          == [(1, 6, 9), (2, 7, 10), (3, 8, 11), (4, 9, 12)], "Main: four context buttons")
    check([c["name"] for c in main["controls"] if c.get("hasSwitchCallback")] == ["Scope", "Mode"],
          "Main: switch callbacks on Scope and Mode")
    check(m["Scope"]["hasPaint"] and m["Run"]["mode"] == "toggle" and m["Tap"]["mode"] == "momentary",
          "Main: Scope a widget, Run a toggle pad, Tap a momentary one")
    texts = {n: m[n]["values"][0]["text"] for n in ("Tune", "Depth", "Wave")}
    check(texts == {"Tune": "-5 st", "Depth": "+25%", "Wave": "Saw"},
          "Main: formatted texts and the list's: %s" % texts)
    check(not m["Hidden"]["visible"], "Main: a hidden control")
    check([b["controlId"] for b in lower["buttons"]] == [32, None, None, None]
          and all(b["controlId"] is None for b in upper["buttons"] + empty["buttons"]),
          "Lower: one context button; Upper and Empty none")
    check(empty["controls"] == [], "Empty: no controls")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lib", default=os.environ.get("ANTON_LIB", str(REPO / "build" / "libanton.so")))
    args = parser.parse_args()

    made = subprocess.run([sys.executable, str(REPO / "tools" / "make_grid_presets.py"), "--check"],
                          capture_output=True, text=True)
    check(made.returncode == 0, "the presets are what tools/make_grid_presets.py makes %s"
          % made.stderr.strip())

    an = rec.z.anton(args.lib)
    with tempfile.TemporaryDirectory(prefix="grid-fixtures-") as work:
        an.create(str(Path(work) / "instance"), transport=rec.z.ANTON_TRANSPORT_INTERNAL,
                  timeout_ms=rec.LOAD_TIMEOUT_MS)
        try:
            recorded = {}
            for slot, (preset, layout, recording) in enumerate(FIXTURES):
                views, errors = rec.record(an, slot, GRID / preset, layout)
                check(not errors, "%s: no errors logged while loading %s" % (preset, errors))
                text = rec.dump(views)
                old = (GRID / recording).read_text(encoding="utf-8")
                check(text == old, "%s: the page views as recorded in %s %s"
                      % (preset, recording, "" if text == old else
                         "(differences: %s; re-record: tests/fixtures/grid/README.md)"
                         % "; ".join(rec.differences(json.loads(old), views))))
                recorded[preset] = json.loads(old)
            check_grid_test(recorded["Grid_Test.eproj"])
            base = len(FIXTURES)
            for slot, (preset, layout, recording) in enumerate(PRESET_VIEWS, base):
                views, errors = rec.record(an, slot, preset, layout)
                check(not errors, "%s (%s): no errors logged while loading %s"
                      % (preset.name, layout, errors))
                text = rec.dump(views)
                old = (PRESET_PAGES / recording).read_text(encoding="utf-8")
                check(text == old and all(v["grid"]["device"] == layout for v in views),
                      "%s (%s): the page views as recorded in %s %s"
                      % (preset.name, layout, recording, "" if text == old else
                         "(differences: %s; re-record: tests/fixtures/presets-pages/README.md)"
                         % "; ".join(rec.differences(json.loads(old), views))))
            check_grid_test_mini(recorded["Grid_Test_Mini.eproj"])
            base += len(PRESET_VIEWS)
            for slot, (preset, layout, recording) in enumerate(PRESET_DETAILS, base):
                views, errors = rec.record_held(an, slot, preset, layout, HELD_STEP)
                check(not errors, "%s (%s, step %d held): no errors logged %s"
                      % (preset.name, layout, HELD_STEP, errors))
                text = rec.dump(views)
                old = (PRESET_PAGES / recording).read_text(encoding="utf-8")
                check(text == old and views[0]["overlay"]["page"] == views[1]["page"]["id"],
                      "%s (%s, step %d held): the page view with the detail shown and the "
                      "detail page's as recorded in %s %s"
                      % (preset.name, layout, HELD_STEP, recording, "" if text == old else
                         "(differences: %s; re-record: tests/fixtures/presets-pages/README.md)"
                         % "; ".join(rec.differences(json.loads(old), views))))

            # the lane: declared by the modulation from the start
            slot = len(FIXTURES)
            rec.record(an, slot, GRID / "Grid_Test.eproj", "auto", keep=True)
            lanes = {l["name"]: l for l in an.lanes(slot, timeout_ms=10000)}
            lane = lanes.get("Grid LFO", {})
            check(lane.get("declared") == "-1..1" and lane.get("range") == "-1..1",
                  "Grid Test: the lane Grid LFO, declared -1..1: %s" % lane)
            an.source_unload(slot, timeout_ms=rec.LOAD_TIMEOUT_MS)

            if ACID.exists():
                views, _ = rec.record(an, slot, ACID, "auto")
                setup = views[2] if len(views) > 2 else {"controls": [], "page": {}}
                check(setup["page"].get("name") == "Setup" and sorted(rows_used(setup)) == [1, 2, 4, 6],
                      "Acid Machine (data/): its Setup page's rows 3 and 5 empty: %s"
                      % sorted(rows_used(setup)))
            else:
                print("SKIP Acid Machine: no %s" % ACID)
        finally:
            an.destroy()

    if failures:
        print("%d FAILED" % len(failures))
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
