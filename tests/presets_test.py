#!/usr/bin/env python3
"""presets_test.py - the modulation presets shipped with Anton
(presets/Automation/*.eproj, presets/README.md) through libanton:

- the files are what tools/make_presets.py makes from tools/presets/;
- each preset loaded as a source: its page view (the controls by name, the
  groups, the scope a Custom control with a paint callback, the hidden CC
  controls hidden), its lanes with their names and declared ranges (-1..1:
  "LFO", "LFO 1", "LFO 2", "Random"; 0..1: "Env", "Steps"), reported from
  the start;
- the lanes' samples within their ranges and moving (the LFOs and Random
  free-running, Steps synced: running on at the transport's last tempo with
  none rolling); a control turned changes the modulation (Basic LFO's Shape
  to Square at Depth 50: only -0.5 and 0.5), kept through a state get and
  set as the preset's values;
- Envelope: the manual Trigger (or, with --jack, notes into the source's
  input) makes the lane rise to the peak, hold the sustain and fall to 0
  on the release; its Legato: with it on, the manual Trigger as before, and
  (with --jack) a second note while the first is held makes no new attack
  and the release starts at the last note off; with it off the second note
  starts a new attack;
- the scopes watched as Lua widgets: frames recorded, no impure call in a
  paint (paint purity), no watchdog cut, no error in the log;
- without the modulation module (as on a unit: `modulation = false` before
  the script) a preset makes no lane and its scope says "Needs Anton";
- with --jack: Basic LFO's MIDI CC output (Send CC on, CC 1 on its source's
  client, the lane's 0..1 of 0..127) and Steps synced to a JACK timebase
  master (150 BPM: the pattern's values as CC 74, one a sixteenth).
- the Sequencer bank (presets/Sequencer): Step Seq (three pages: the
  notes, velocity and on, probability and ratchets) and Euclid Drums (the
  four voices' rows, a setup page): their pages and controls, their widgets
  (Custom controls with a paint, watched: no impure call), their patterns
  made (1 and 4), none without the engine ("Needs Anton"); with --jack,
  under a JACK timebase master at 120 BPM: Step Seq's notes on the
  sixteenths (within 1 ms of the transport's grid), each step's note on its
  step, none on the steps that are off, the ratchet's second note half a
  step on; Euclid Drums' four voices on channel 10, each hit on its
  Euclidean step (kick E(4,16), snare E(2,16) rotated 4, hat E(7,16), perc
  E(3,8) rotated 2), on the grid; a transpose turned moves the notes.

The screens are tests/presets.sim's (tests/run.sh), with the modulations
stopped for deterministic pixels.

    tests/presets_test.py [--lib build/libanton.so] [--jack]
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import anton as z  # noqa: E402
import anton_widget  # noqa: E402

PRESETS = REPO / "presets" / "Automation"
SEQUENCER = REPO / "presets" / "Sequencer"
JACKTEST = REPO / "build" / "jacktest"
SCOPE = 40
JACK_NAMES = {0: "anton-pt-lfo", 2: "anton-pt-env", 3: "anton-pt-steps"}
failures = []

# slot, file, lanes and their ranges, groups, some controls by name
EXPECT = [
    (0, "Basic_LFO", {"LFO": "-1..1"}, ["LFO", "Level", "Shape", "MIDI CC", "Scope"],
     ["Shape", "Rate", "Sync", "Division", "Depth", "Offset", "Phase", "Width", "Retrig",
      "Send CC", "CC Num", "CC Ch"]),
    (1, "Dual_LFO", {"LFO 1": "-1..1", "LFO 2": "-1..1"},
     ["LFO 1", "Level", "Shape", "MIDI CC", "LFO 2", "Scope"],
     ["Shape", "Rate", "Sync", "Division", "Depth", "Offset", "Phase", "Width", "Retrig",
      "Send CC", "CC Num", "CC Ch"]),
    (2, "Envelope", {"Env": "0..1"}, ["ADSR", "Notes", "Manual", "MIDI CC", "Scope"],
     ["Attack", "Decay", "Sustain", "Release", "Velocity", "Channel", "Trigger", "Legato",
      "Send CC"]),
    (3, "Steps", {"Steps": "0..1"}, ["Steps", "Pattern", "MIDI CC", "Scope"],
     [str(i) for i in range(1, 17)] + ["Length", "Division", "Glide", "Send CC"]),
    (4, "Random", {"Random": "-1..1"}, ["Random", "Level", "Sequence", "MIDI CC", "Scope"],
     ["Rate", "Sync", "Division", "Smooth", "Depth", "Offset", "Seed", "Retrig", "Send CC"]),
]
RANGES = {"-1..1": (-1.0, 1.0), "0..1": (0.0, 1.0)}


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


class Log:
    def __init__(self, an):
        self.an = an
        self.lines = []

    def take(self):
        self.lines += self.an.read_log()[0]
        return self.lines


def lane(an, slot, name):
    for entry in an.lanes(slot):
        if entry["name"] == name:
            return entry
    return None


def collect(an, seconds):
    """{(slot, name): [values]} of the lanes' samples for that long"""
    out = {}
    t0 = time.time()
    while time.time() - t0 < seconds:
        samples, _ = an.read_lanes()
        for slot, name, value, _ in samples:
            out.setdefault((slot, name), []).append(value)
        time.sleep(0.005)
    return out


def test_files():
    print("-- the files: what tools/make_presets.py makes")
    result = subprocess.run([sys.executable, str(REPO / "tools" / "make_presets.py"), "--check"],
                            capture_output=True, text=True)
    check(result.returncode == 0, "presets/Automation and presets/Sequencer are up to date with "
          "tools/presets/ %s"
          % result.stderr.strip())


def test_pages_and_lanes(an, jack):
    print("-- each preset: its page, its lanes and their declared ranges")
    for slot, key, lanes, groups, names in EXPECT:
        # with JACK, clients for the CC outputs and the notes
        an.source_load(slot, PRESETS / (key + ".eproj"),
                       jackname=JACK_NAMES.get(slot) if jack else None, timeout_ms=60000)
        # declared from the start, whatever has been seen
        for name, declared in lanes.items():
            entry = lane(an, slot, name)
            check(entry is not None and entry["declared"] == declared
                  and entry["range"] == declared,
                  "%s: lane \"%s\" declared %s at once (samples %s)"
                  % (key, name, declared, entry and entry["samples"]))
        view = an.page_view(slot)
        controls = {c["name"]: c for c in view["controls"]}
        visible = [c for c in view["controls"] if c["visible"]]
        check(all(n in controls and controls[n]["visible"] for n in names),
              "%s: the controls %s" % (key, ", ".join(names[:6]) + " ..."))
        check([g["name"] for g in view.get("groups", []) if g["name"] in groups] == groups
              or sorted(set(g["name"] for g in view.get("groups", []))) == sorted(set(groups)),
              "%s: the groups %s" % (key, [g["name"] for g in view.get("groups", [])]))
        scope = [c for c in view["controls"] if c["id"] == SCOPE]
        check(scope and scope[0]["custom"] and scope[0]["hasPaint"]
              and scope[0]["span"]["columns"] == 6 and scope[0]["span"]["rows"] >= 2,
              "%s: the scope, a Custom control with its paint, %s" % (
                  key, scope and (scope[0]["cell"], scope[0]["span"])))
        hidden = [c["name"] for c in view["controls"] if not c["visible"]]
        check(hidden and all(n == "CC Out" for n in hidden)
              and all(c["cell"]["row"] <= 6 and c["cell"]["column"] <= 6 for c in visible)
              and len(visible) <= 36,
              "%s: one page of the 6 x 6 grid (%d visible), the CC outputs hidden (%d)"
              % (key, len(visible), len(hidden)))


def test_running(an):
    print("-- the lanes run: within their ranges and moving")
    seen = collect(an, 1.5)
    for slot, key, lanes, _, _ in EXPECT:
        for name, declared in lanes.items():
            values = seen.get((slot, name), [])
            lo, hi = RANGES[declared]
            inside = all(lo - 1e-6 <= v <= hi + 1e-6 for v in values)
            if name == "Env":
                check(len(values) > 50 and inside and max(values) == 0,
                      "%s: \"%s\" at 0 without a note (%d samples)" % (key, name, len(values)))
                continue
            spread = max(values) - min(values) if values else 0
            distinct = len(set(round(v, 4) for v in values))
            check(len(values) > 50 and inside and spread > 0.3 and distinct > 3,
                  "%s: \"%s\" within %s and moving (%d samples, %.2f..%.2f, %d values)"
                  % (key, name, declared, len(values), min(values) if values else 0,
                     max(values) if values else 0, distinct))


def square_check(an, what):
    values = collect(an, 0.6).get((0, "LFO"), [])
    levels = set(round(v, 3) for v in values)
    return check(values and levels <= {-0.5, 0.5} and len(levels) == 2,
                 "Basic LFO %s: Square at Depth 50, only -0.5 and 0.5 (%s)"
                 % (what, sorted(levels)[:6]))


def test_controls_and_state(an, work):
    print("-- a control turned changes the modulation; kept by the state")
    an.set_value(0, 1, 4)  # Shape: Square
    an.set_value(0, 5, 50)  # Depth 50 %
    time.sleep(0.2)
    square_check(an, "turned")
    state = work / "basic.json"
    an.state_get(0, str(state))
    an.set_value(0, 1, 0)
    time.sleep(0.2)
    values = collect(an, 0.4).get((0, "LFO"), [])
    check(len(set(round(v, 3) for v in values)) > 10, "back to Sine: the lane moves smoothly")
    an.state_set(0, str(state), timeout_ms=60000)
    time.sleep(0.3)
    shape = [c for c in an.page_view(0)["controls"] if c["name"] == "Shape"][0]
    check(shape["values"][0]["value"] == 4, "the state restored the Shape: %s"
          % shape["values"][0]["text"])
    square_check(an, "restored")
    an.set_value(0, 1, 0)
    an.set_value(0, 5, 100)


def envelope_level(an, seconds):
    values = collect(an, seconds).get((2, "Env"), [])
    return values


def test_envelope(an, jack):
    print("-- Envelope: rise, sustain, release (%s)" % ("notes over JACK" if jack else "Trigger"))
    if jack:
        notes = jacktest("anton-pt-env", "0.5:on=60", "1.3:off=60", seconds=2.4)
        time.sleep(0.2)
        values = envelope_level(an, 2.6)
        jack_events(notes)
    else:
        an.set_value(2, 7, 1)
        values = envelope_level(an, 0.8)
        an.set_value(2, 7, 0)
        values += [None] + envelope_level(an, 1.2)
    held = [v for v in values if v is not None]
    peak = max(held) if held else 0
    top = held.index(peak) if held else 0
    after = held[top:]
    # the sustain: 70 % (the Decay 251 ms, the Release 631 ms)
    sustained = [v for v in after if abs(v - 0.7) < 0.01]
    check(peak > 0.97 and len(sustained) > 20 and after and after[-1] == 0,
          "the lane rises to the peak (%.3f), holds the sustain (%d samples at 0.7) and falls "
          "to 0 (%.3f)" % (peak, len(sustained), after[-1] if after else -1))


LEGATO = 11


def overlapping_notes(an):
    """Envelope's lane over two overlapping notes (60 on, 62 on in its
    sustain, 60 off, 62 off): [(time, value)], from the first peak on"""
    notes = jacktest("anton-pt-env", "0.5:on=60", "1.5:on=62", "1.9:off=60", "2.4:off=62",
                     seconds=3.4)
    time.sleep(0.2)
    values = []
    t0 = time.time()
    while time.time() - t0 < 3.6:
        samples, _ = an.read_lanes()
        values += [(time.time(), v) for s, name, v, _ in samples if (s, name) == (2, "Env")]
        time.sleep(0.005)
    jack_events(notes)
    first = next((i for i, (_, v) in enumerate(values) if v > 0.97), len(values))
    return values[first:]


def after_sustain(levels):
    """the levels from the first at the sustain (0.7) on"""
    return levels[next((i for i, v in enumerate(levels) if abs(v - 0.7) < 0.01), len(levels)):]


def sustained(values):
    """how long the lane stayed at the sustain (0.7), in seconds"""
    at = [t for t, v in values if abs(v - 0.7) < 0.01]
    return (at[-1] - at[0]) if at else 0


def test_legato(an, jack):
    print("-- Envelope's Legato (%s)" % ("overlapping notes over JACK" if jack else "Trigger"))
    an.set_value(2, LEGATO, 1)
    time.sleep(0.1)
    legato = [c for c in an.page_view(2)["controls"] if c["name"] == "Legato"]
    check(legato and legato[0]["values"][0]["value"] == 1, "Legato turned on")
    if not jack:
        # the manual Trigger is not a note: as without Legato
        an.set_value(2, 7, 1)
        values = envelope_level(an, 0.8)
        an.set_value(2, 7, 0)
        values += envelope_level(an, 1.2)
        rest = after_sustain(values)
        check(values and max(values) > 0.97 and len(rest) > 20 and rest[-1] == 0,
              "with Legato on the Trigger rises to the peak (%.3f), sustains and is released"
              % (max(values) if values else -1))
        an.set_value(2, LEGATO, 0)
        return
    # on: the second note goes on at the sustain, the first's note off does
    # not release it, the last's does: at the sustain from 0.26 s after the
    # first note (attack and decay) to the last note off, 1.64 s (released
    # at the first's note off: 1.14 s)
    rest = overlapping_notes(an)
    levels = [v for _, v in rest]
    after = after_sustain(levels)
    held = sustained(rest)
    check(after and max(after) < 0.75 and 1.4 < held < 1.9 and levels[-1] == 0,
          "Legato on: no new attack at the second note (%.3f at most after the sustain), "
          "released at the last note off (%.2f s at the sustain), to 0 (%.3f)"
          % (max(after) if after else -1, held, levels[-1] if levels else -1))
    # off: the second note starts a new attack from the sustain
    an.set_value(2, LEGATO, 0)
    time.sleep(0.1)
    rest = overlapping_notes(an)
    levels = [v for _, v in rest]
    second = after_sustain(levels)
    check(second and max(second) > 0.97 and levels[-1] == 0,
          "Legato off: a new attack at the second note (%.3f after the sustain), to 0 (%.3f)"
          % (max(second) if second else -1, levels[-1] if levels else -1))


def test_widgets(an, log):
    print("-- the scopes as widgets: frames, paint purity, no errors")
    for slot, key, _, _, _ in EXPECT:
        an.widget_watch(slot, SCOPE, True)
    time.sleep(1.0)
    for slot, key, _, _, _ in EXPECT:
        data, generation = an.widget_frame(slot, SCOPE)
        ops = anton_widget.decode(data).ops if data else []
        lines = sum(1 for op in ops if op.name in ("line", "fillRect"))
        texts = [op.fields.get("text", "") for op in ops if op.name == "text"]
        check(generation > 5 and lines > 10 and texts,
              "%s: its scope recorded again and again (generation %d), %d lines or bars, %s"
              % (key, generation, lines, texts[:1]))
        an.widget_watch(slot, SCOPE, False)
    for slot, control, key in ((SEQ_SLOT, 90, "Step Seq"), (DRUMS_SLOT, 40, "Euclid Drums")):
        an.widget_watch(slot, control, True)
        an.request_paint(slot, control)
        time.sleep(0.3)
        data, generation = an.widget_frame(slot, control)
        ops = anton_widget.decode(data).ops if data else []
        texts = [op.fields.get("text", "") for op in ops if op.name == "text"]
        check(generation >= 1 and len(ops) > 20 and texts,
              "%s: its widget recorded (%d ops, %s)" % (key, len(ops), texts[:2]))
        an.widget_watch(slot, control, False)
    stats = an.stats()
    impure = stats["widgets"]["impure"]
    check(impure["total"] == 0, "paint purity: no impure call in a paint (%s)" % impure["byApi"])
    check(stats["luaWatchdog"]["cuts"] == 0, "no watchdog cut: %s" % stats["luaWatchdog"])
    errors = [t for level, _, t in log.take() if level == z.ANTON_LOG_ERROR]
    check(not errors, "no error lines in the log: %s" % errors[:3])
    lua = [t for _, _, t in log.lines if "lua" in t.lower() and ("error" in t.lower()
                                                                  or "attempt" in t)]
    check(not lua, "no Lua error: %s" % lua[:3])


def test_without_engine(an, work, log):
    print("-- without the modulation module (a unit): \"Needs Anton\", nothing else")
    patterns_before = an.stats()["modulation"]["patterns"]
    for key, widget in (("Basic_LFO", SCOPE), ("Envelope", SCOPE), ("Steps", SCOPE),
                        ("Step_Seq", 90), ("Euclid_Drums", 40)):
        folder = SEQUENCER if key in ("Step_Seq", "Euclid_Drums") else PRESETS
        project = json.loads((folder / (key + ".eproj")).read_text(encoding="utf-8"))
        # false: a global made lazily comes back when it is nil (the script
        # only asks "if not modulation")
        project["lua"] = "modulation = false\n" + project["lua"]
        path = work / (key + "-unit.eproj")
        path.write_text(json.dumps(project), encoding="utf-8")
        an.source_load(10, path, timeout_ms=60000)
        time.sleep(0.2)
        an.request_paint(10, widget)
        time.sleep(0.1)
        data, _ = an.widget_frame(10, widget)
        texts = [op.fields.get("text", "") for op in anton_widget.decode(data).ops
                 if op.name == "text"] if data else []
        check(not an.lanes(10) and any("Needs Anton" in t for t in texts)
              and an.stats()["modulation"]["patterns"] == patterns_before,
              "%s: no lane, no pattern, its widget says %s" % (key, texts))
    an.source_unload(10)
    errors = [t for level, _, t in log.take() if level == z.ANTON_LOG_ERROR]
    check(not errors, "no error lines in the log: %s" % errors[:3])


def build_jacktest():
    source = HERE / "tools" / "jacktest.c"
    if JACKTEST.exists() and JACKTEST.stat().st_mtime >= source.stat().st_mtime:
        return True
    JACKTEST.parent.mkdir(parents=True, exist_ok=True)
    return subprocess.run(["cc", "-O2", "-o", str(JACKTEST), str(source), "-ljack", "-lm"],
                          stderr=subprocess.DEVNULL).returncode == 0


def jacktest(target, *args, seconds=3.0):
    return subprocess.Popen([str(JACKTEST), target, "--seconds", str(seconds), "--wait", "20"]
                            + [str(a) for a in args], stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, text=True)


def jack_events(process):
    out, _ = process.communicate(timeout=120)
    rate, events = 48000, []
    for line in out.splitlines():
        parts = line.split()
        if parts[:1] == ["rate"]:
            rate = int(parts[1])
        elif parts[:1] == ["ev"]:
            events.append((int(parts[1]), int(parts[2]), bytes(int(b, 16) for b in parts[4:]),
                           parts[3] == "1"))
    return rate, events


def ccs(events, number, rolling_only=False):
    return [(frame, d[2]) for frame, _, d, rolling in events
            if len(d) == 3 and d[0] == 0xB0 and d[1] == number and (rolling or not rolling_only)]


def test_replaced(an, work):
    """A preset loaded or restored into a slot that held another: the ring
    hands out only the new preset's lanes (it kept the old one's last samples
    after a load: electra-engine, 2026-12-14)."""
    print("-- a slot's preset replaced: no samples of the old one's lanes")
    slot = 20
    an.source_load(slot, PRESETS / "Basic_LFO.eproj", timeout_ms=60000)
    time.sleep(0.3)
    an.state_get(slot, str(work / "replaced-lfo.json"))
    for target, old, new, how in (("Random", "LFO", "Random", "load"),
                                  ("restore", "Random", "LFO", "state set")):
        time.sleep(0.3)  # the old preset's samples in the ring, unread
        if how == "load":
            an.source_load(slot, PRESETS / (target + ".eproj"), timeout_ms=60000)
        else:
            an.state_set(slot, str(work / "replaced-lfo.json"), timeout_ms=60000)
        seen = collect(an, 0.5)
        names = sorted(name for (s, name) in seen if s == slot)
        check(names == [new],
              "after a %s: only the new preset's lane \"%s\" (%s)" % (how, new, names))
    an.source_unload(slot, timeout_ms=30000)


def test_jack_cc(an):
    print("-- JACK: the MIDI CC outputs; Steps synced to a timebase master")
    # Basic LFO: Send CC on (CC 1, channel 1): the sine as 0..127
    record = jacktest("anton-pt-lfo", seconds=2.0)
    time.sleep(0.3)
    an.set_value(0, 10, 1)
    rate, events = jack_events(record)
    values = [v for _, v in ccs(events, 1)]
    check(len(values) > 50 and min(values) <= 2 and max(values) >= 125,
          "Basic LFO: CC 1 on its client, the lane's -1..1 as 0..127 (%d CCs, %s..%s)"
          % (len(values), min(values) if values else None, max(values) if values else None))
    an.set_value(0, 10, 0)

    # Steps: Send CC on (CC 74); a master at 150 BPM: a sixteenth 100 ms
    an.set_value(3, 20, 1)
    master = jacktest("anton-pt-steps", "--master", 150, "0.3:locate=0", "0.5:start",
                      seconds=3.0)
    rate, events = jack_events(master)
    an.set_value(3, 20, 0)
    edges = ccs(events, 74, rolling_only=True)
    pattern = [round(v / 100 * 127) for v in (100, 25, 50, 0, 75, 25, 50, 0, 100, 50, 75, 25,
                                              50, 0, 75, 25)]
    values = [v for _, v in edges]
    gaps = [(b[0] - a[0]) / rate * 1000 for a, b in zip(edges, edges[1:])]
    # each change a step's value; between changes a whole number of sixteenths
    # (within 12 ms: a CI's JACK period is 21 ms)
    on_grid = [g for g in gaps if abs(g - 100 * round(g / 100.0)) < 12 and round(g / 100.0) >= 1]
    check(len(values) >= 10 and set(values) <= set(pattern) and len(on_grid) >= len(gaps) - 2,
          "Steps: CC 74 a step's value at each change, on the master's sixteenths (%d changes, "
          "%d of %d gaps on the grid: %s)" % (len(values), len(on_grid), len(gaps),
                                              ["%.0f" % g for g in gaps[:8]]))


# --- the Sequencer bank ---

SEQ_NOTES = [36, 36, 48, 36, 39, 36, 43, 46, 36, 36, 48, 36, 41, 39, 43, 34]
SEQ_OFF = {3, 11}  # 0-based: steps 4 and 12
SEQ_SLOT, DRUMS_SLOT = 5, 6
SEQ_JACK = {SEQ_SLOT: "anton-pt-seq", DRUMS_SLOT: "anton-pt-drums"}


def euclid(hits, steps, rotate):
    """Bjorklund, rotated right (modulation.euclid)"""
    if hits == 0:
        return [False] * steps
    a, b = [[1]] * hits, [[0]] * (steps - hits)
    while len(b) > 1:
        m = min(len(a), len(b))
        merged = [a[i] + b[i] for i in range(m)]
        rest = a[m:] if len(a) > m else b[m:]
        a, b = merged, rest
    flat = sum(a + b, [])
    return [bool(flat[(i - rotate) % steps]) for i in range(steps)]


DRUMS = {36: euclid(4, 16, 0), 38: euclid(2, 16, 4), 42: euclid(7, 16, 0), 39: euclid(3, 8, 2)}


def test_sequencer_pages(an, jack):
    print("-- the Sequencer bank: pages, controls, widgets, patterns")
    for slot, key in ((SEQ_SLOT, "Step_Seq"), (DRUMS_SLOT, "Euclid_Drums")):
        an.source_load(slot, SEQUENCER / (key + ".eproj"), jackname=SEQ_JACK[slot] if jack else None,
                       timeout_ms=60000)
    pages = [p["name"] for p in an.pages(SEQ_SLOT)["pages"]]
    names = {c["name"]: c for c in an.page_view(SEQ_SLOT, 1)["controls"]}
    widget = names.get("Steps")
    check(pages == ["Notes", "Velocity", "Chance"]
          and all(str(i) in names for i in range(1, 17))
          and all(n in names for n in ("Length", "Division", "Swing", "Transpose", "Gate",
                                       "Channel"))
          and widget and widget["custom"] and widget["hasPaint"],
          "Step Seq: pages %s; page 1 the 16 notes, Length, Division, Swing, Transpose, Gate, "
          "Channel and its widget (a Custom control with its paint)" % pages)
    two = {c["name"] for c in an.page_view(SEQ_SLOT, 2)["controls"]}
    three = {c["name"] for c in an.page_view(SEQ_SLOT, 3)["controls"]}
    check(all("Vel %d" % i in two and "On %d" % i in two for i in range(1, 17))
          and all("Prob %d" % i in three and "Ratch %d" % i in three for i in range(1, 17))
          and "Seed" in three,
          "Step Seq: page 2 the velocities and the on pads, page 3 probability, ratchets, seed")
    pages = [p["name"] for p in an.pages(DRUMS_SLOT)["pages"]]
    view = an.page_view(DRUMS_SLOT, 1)
    rings = [c for c in view["controls"] if c["name"] == "Rings"]
    counts = {n: sum(1 for c in view["controls"] if c["name"] == n)
              for n in ("Hits", "Steps", "Rotate", "Note", "Vel", "Prob")}
    groups = [g["name"] for g in view.get("groups", [])]
    setup = {c["name"] for c in an.page_view(DRUMS_SLOT, 2)["controls"]}
    check(pages == ["Rhythm", "Setup"] and set(counts.values()) == {4}
          and all(v in groups for v in ("Kick", "Snare", "Hat", "Perc"))
          and rings and rings[0]["hasPaint"]
          and {"Division", "Swing", "Channel", "Seed", "Mute Kick", "Mute Perc"} <= setup,
          "Euclid Drums: pages %s; a row a voice (%s) of Hits, Steps, Rotate, Note, Vel, Prob; "
          "its rings widget; the setup page" % (pages, groups))
    stats = an.stats()["modulation"]
    check(stats["patterns"] >= 5 and not an.lanes(SEQ_SLOT) and not an.lanes(DRUMS_SLOT),
          "their patterns made (Step Seq 1, Euclid Drums 4: %d in all), no lanes"
          % stats["patterns"])


def grid_offsets(onsets, rate, bpm, step, latency_step=None):
    """the onsets' offsets (ms) from the step grid, the latency (a constant:
    found on the latency_step grid as the one that puts most of them
    nearest, so a ratchet's note between steps does not move it) out; the
    roll's first beat left out (pattern_test.py's grid_spread)"""
    beat_ms = 60000.0 / bpm
    beats = [f / rate * bpm / 60.0 for f in onsets]
    beats = [b for b in beats if b >= 1.0]

    def offsets(latency_ms, grid):
        lb = latency_ms / beat_ms
        return [(b - lb - round((b - lb) / grid) * grid) * beat_ms for b in beats]
    if not beats:
        return 99.0, 0.0

    def most(latency_ms):
        o = sorted(abs(x) for x in offsets(latency_ms, latency_step or step))
        return o[int(len(o) * 0.8)]
    best = min((x * 0.25 for x in range(0, 800)), key=most)
    o = offsets(best, step)
    middle = sorted(o)[len(o) // 2]
    return max(abs(x - middle) for x in o), best + middle


def note_ons(events, channel):
    return [(tf, d[1]) for _, tf, d, rolling in events
            if rolling and len(d) == 3 and d[0] == 0x90 + channel - 1 and d[2] > 0]


def test_sequencer_jack(an):
    print("-- the Sequencer bank under a JACK timebase master (120 BPM)")
    rec = jacktest(SEQ_JACK[DRUMS_SLOT], seconds=5.0)
    master = jacktest(SEQ_JACK[SEQ_SLOT], "--master", 120, "--bbt-offset", "0.2:locate=0",
                      "0.5:start", seconds=5.0)
    rate, events = jack_events(master)
    _, drums = jack_events(rec)
    seq = note_ons(events, 1)
    spread, latency = grid_offsets([f for f, _ in seq], rate, 120, 0.125, 0.25)
    lb = latency / 1000 * 2
    wrong, offs, ratchets = [], 0, 0
    for f, n in seq:
        position = (f / rate * 2 - lb) / 0.25
        k = int(round(position * 2)) / 2.0
        step = int(k) % 16
        if k != int(k):
            ratchets += 1 if step == 14 else 0
            wrong += [] if step == 14 else [(k, n)]
            continue
        offs += 1 if step in SEQ_OFF else 0
        if n != SEQ_NOTES[step]:
            wrong.append((k, n))
    check(len(seq) >= 25 and spread < 1.0 and not wrong and offs == 0 and ratchets >= 2,
          "Step Seq: %d note ons within %.3f ms of the sixteenths (latency %.1f ms), each step's "
          "note on its step %s, none on steps 4 and 12, step 15's ratchet half a step on (%d)"
          % (len(seq), spread, latency, wrong[:4], ratchets))
    hits = note_ons(drums, 10)
    dspread, dlatency = grid_offsets([f for f, _ in hits], rate, 120, 0.25)
    dlb = dlatency / 1000 * 2
    misplaced = []
    for f, n in hits:
        k = int(round((f / rate * 2 - dlb) / 0.25))
        pattern = DRUMS.get(n)
        if pattern is None or not pattern[k % len(pattern)]:
            misplaced.append((k, n))
    voices = sorted(set(n for _, n in hits))
    check(len(hits) >= 30 and dspread < 1.0 and not misplaced and voices == [36, 38, 39, 42],
          "Euclid Drums: %d hits on channel 10 of %s within %.3f ms of the grid, each on its "
          "voice's Euclidean step %s" % (len(hits), voices, dspread, misplaced[:4]))
    # a transpose turned: the notes an octave up
    an.set_value(SEQ_SLOT, 84, 12)
    time.sleep(0.2)
    master = jacktest(SEQ_JACK[SEQ_SLOT], "--master", 120, "0.2:locate=0", "0.5:start",
                      seconds=2.5)
    _, events = jack_events(master)
    notes = set(n for _, n in note_ons(events, 1))
    check(notes and min(notes) >= min(SEQ_NOTES) + 12,
          "Step Seq transposed +12: the notes an octave up (%s)" % sorted(notes))
    an.set_value(SEQ_SLOT, 84, 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lib", default=str(REPO / "build" / "libanton.so"))
    parser.add_argument("--jack", action="store_true")
    args = parser.parse_args()

    test_files()
    an = z.anton(args.lib)
    work = Path(tempfile.mkdtemp(prefix="anton-presets-"))
    an.create(str(work), lane_rate=1000,
              transport=z.ANTON_TRANSPORT_JACK if args.jack else z.ANTON_TRANSPORT_MIDI)
    log = Log(an)
    log.take()
    log.lines = []
    if args.jack and not check(build_jacktest(), "build/jacktest built"):
        return 1
    test_pages_and_lanes(an, args.jack)
    test_running(an)
    test_controls_and_state(an, work)
    test_envelope(an, args.jack)
    test_legato(an, args.jack)
    if args.jack:
        test_jack_cc(an)
    test_replaced(an, work)
    test_sequencer_pages(an, args.jack)
    if args.jack:
        test_sequencer_jack(an)
    test_widgets(an, log)
    test_without_engine(an, work, log)
    for slot, *_ in EXPECT:
        an.source_unload(slot, timeout_ms=30000)
    for slot in (SEQ_SLOT, DRUMS_SLOT):
        an.source_unload(slot, timeout_ms=30000)
    an.destroy()
    print("%d failure(s)" % len(failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
