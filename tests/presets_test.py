#!/usr/bin/env python3
"""presets_test.py - the modulation presets shipped with Anton
(presets/Automation/*.eproj, presets/README.md) through libanton:

- the files are what tools/make_presets.py makes from tools/presets/;
- each preset loaded as a source: its page view (the controls by name, the
  groups, the scope a Custom control with a paint callback, the hidden CC
  controls hidden), its lanes with their names and declared ranges (-1..1:
  "LFO", "LFO 1", "LFO 2", "Random"; 0..1: "Env", "Steps"), reported from
  the start, and no other (their anton.lv2 outputs, {output = N}, inert
  outside the plugin);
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
- the Sequencer bank (presets/Sequencer): Step Seq (four pages: the
  steps' pads, the notes, velocity and on, probability and ratchets) and Euclid Drums (the
  four voices' rows, a setup page): their pages and controls, their widgets
  (Custom controls with a paint, watched: no impure call), their patterns
  made (1 and 4), none without the engine ("Needs Anton"); with --jack,
  under a JACK timebase master at 120 BPM: Step Seq's notes on the
  sixteenths (within 1 ms of the transport's grid), each step's note on its
  step, none on the steps that are off, the ratchet's second note half a
  step on; Euclid Drums' four voices on channel 10, each hit on its
  Euclidean step (kick E(4,16), snare E(2,16) rotated 4, hat E(7,16), perc
  E(3,8) rotated 2), on the grid; a transpose turned moves the notes.
- the Mini layouts of the Automation bank: their pages, scopes and hidden CC
  outputs, the same lanes declared and running, controls turned by their
  Mini ids, pushes on the toggles (Sync, Send CC, Legato), Envelope's
  Trigger pushed and pressed, the pages turned; with --jack Steps' CC
  output pushed on, synced; the scopes recorded, no impure call;
- the Mini layouts (anton_source_layout "mini") of the Sequencer bank:
  their pages (the 4 x 2 grid on each, at most eight shown controls on pots
  1-8, Prev and Next on the context buttons), the same patterns (with
  --jack: the same notes on the same steps, the transpose), the knob pushes
  (switch_pot, switch_control: a step on or off, its knobs grey; a voice
  muted), the context buttons pushed and pressed as pads (Multi, Clear,
  Mute, Prev, Next), Step Seq's Random pad on Setup, Chance's selected step, a Mini state restored as the
  Mini's, the widgets recorded, no impure call, no error;
- Step Seq's step details (docs/native-sequencer-plan.md §8, S1b-2), each
  layout, a copy with a probe that logs the pattern's steps (p:get) and
  the notes p:render gives them: a tap (CLICK) on a step toggles it; a long
  press (LONG; the Mini: a push held 500 ms on a step's knob) opens the
  detail page with the step selected (ANTON_VIEW_OVERLAY, the page view's
  "overlay"), the widget marks it; the knobs are the detail's; a tap while
  it shows selects, with Multi on adds and removes (the last one stays;
  the Mini: Step turned and pushed); "mixed" where the selected steps
  differ; an edit (Note, Velocity, Gate, Ratchet, Micro, Probability, Tie)
  set on every selected step, in the pattern at once (with --jack: the
  notes played); every close (Close pressed or pushed, anton_detail_close,
  a page switch) clears the selection and a tap toggles again; a short
  push on the Mini still toggles; no impure paint, no Lua error.
- Step Seq's Steps pages (a momentary pad a step, a host's pad controller),
  each layout: a tap (anton_set_value 1, then 0; or both at once) toggles
  the step, the pad's colour in the page view its state (on, off, past the
  length; ANTON_VIEW_CHANGED); held 500 ms it opens the detail with that
  step (the pad let go by the script); while the detail shows a press
  selects, with Multi on adds and removes, and the detail stays; the mk2's
  panel leaves the pads uncovered; the Mini's push on a pad; without the
  extension a pad only toggles; the Mini's Multi (button 1: taps pick
  steps, Clear turns them off, a hold opens the detail with them, close
  keeps them, Multi off drops them); with --jack a step turned off by its pad
  plays no longer, one turned on plays.
- Step Seq's pads seen while another page is current (zynthian's Grid
  lights them from the Steps page's view): a step toggled by its On (mk2,
  on Velocity while Notes is current; the Mini's On store while Notes 1-8
  is), in the background and on screen: ANTON_VIEW_CHANGED for the Steps
  page (and the Mini's Vel page) within 300 ms, its pad's colour changed;
  none while idle.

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
STEP_DEFAULTS = [100, 25, 50, 0, 75, 25, 50, 0, 100, 50, 75, 25, 50, 0, 75, 25]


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
        # the anton.lv2 outputs ({output = N}) inert outside the plugin: no
        # lane but the preset's own
        names_ = sorted(l["name"] for l in an.lanes(slot))
        check(names_ == sorted(lanes), "%s: its lanes only, no output's (%s)" % (key, names_))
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
# the Mini layouts of the Sequencer bank
MSEQ_SLOT, MDRUMS_SLOT = 7, 8
SEQ_JACK = {SEQ_SLOT: "anton-pt-seq", DRUMS_SLOT: "anton-pt-drums",
            MSEQ_SLOT: "anton-pt-seqm", MDRUMS_SLOT: "anton-pt-drumsm"}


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
    steps = {c["name"]: c for c in an.page_view(SEQ_SLOT, 1)["controls"]}
    pads = [steps.get(str(i), {}) for i in range(1, 17)]
    check(an.pages(SEQ_SLOT)["current"] == 1
          and all(p.get("type") == "pad" and p.get("mode") == "momentary" for p in pads)
          and [p["id"] for p in pads] == list(range(171, 187))
          and all(p["cell"]["row"] <= 3 for p in pads)
          and {"Length", "Division"} <= set(steps) and steps.get("Steps", {}).get("hasPaint"),
          "Step Seq: page 1 Steps, the first shown: a momentary pad a step (171-186, rows "
          "1-3), Length, Division and the widget")
    names = {c["name"]: c for c in an.page_view(SEQ_SLOT, 2)["controls"]}
    widget = names.get("Steps")
    check(pages == ["Steps", "Notes", "Velocity", "Chance", "Step"]
          and all(str(i) in names for i in range(1, 17))
          and all(n in names for n in ("Length", "Division", "Swing", "Transpose", "Gate",
                                       "Channel"))
          and widget and widget["custom"] and widget["hasPaint"],
          "Step Seq: pages %s; page 2 the 16 notes, Length, Division, Swing, Transpose, Gate, "
          "Channel and its widget (a Custom control with its paint)" % pages)
    two = {c["name"] for c in an.page_view(SEQ_SLOT, 3)["controls"]}
    three = {c["name"] for c in an.page_view(SEQ_SLOT, 4)["controls"]}
    check(all("Vel %d" % i in two and "On %d" % i in two for i in range(1, 17))
          and all("Prob %d" % i in three and "Ratch %d" % i in three for i in range(1, 17))
          and "Seed" in three,
          "Step Seq: page 3 the velocities and the on pads, page 4 probability, ratchets, seed")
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


MINI_GRID = {"columns": 4, "rows": 2, "device": "mini"}


def control_of(an, slot, control):
    """a control of any page of the source in slot: (page, the control)"""
    for page in an.pages(slot)["pages"]:
        for c in an.page_view(slot, page["id"])["controls"]:
            if c["id"] == control:
                return page["id"], c
    return None, None


def values_of(an, slot, control):
    _, c = control_of(an, slot, control)
    return [v["value"] for v in c["values"]] if c else []


def push(an, slot, control=None, pot=None):
    """a knob push and its letting go: switch_control (any page), or
    switch_pot (the current page's) when control is None"""
    if control is None:
        an.switch_pot(slot, pot, True)
        an.switch_pot(slot, pot, False)
    else:
        an.switch_control(slot, control, pot, True)
        an.switch_control(slot, control, pot, False)
    time.sleep(0.25)


def press(an, slot, control):
    """a momentary pad pressed and let go (anton_set_value)"""
    an.set_value(slot, control, 1)
    time.sleep(0.15)
    an.set_value(slot, control, 0)
    time.sleep(0.25)


def check_mini_views(an, slot, key, names):
    """a Mini layout's pages: their names, the 4 x 2 grid on each, at most 8
    shown controls in it and the knobs 1-8 theirs, the context buttons
    (Prev, Next on each, pads with a switch callback, pots 9-12)"""
    pages = an.pages(slot)
    listed = [p["name"] for p in pages["pages"]]
    views = [an.page_view(slot, p["id"]) for p in pages["pages"]]
    grids = all(v["grid"] == MINI_GRID for v in views)
    inside, buttons = True, True
    detail = [p.get("detail", False) for p in pages["pages"]]
    for view, is_detail in zip(views, detail):
        shown = [c for c in view["controls"] if c["visible"] and not c["button"]]
        inside = inside and len(shown) <= 8 and all(
            1 <= c["cell"]["row"] <= 2 and c["cell"]["row"] + c["span"]["rows"] - 1 <= 2
            and 1 <= c["cell"]["column"] and c["cell"]["column"] + c["span"]["columns"] - 1 <= 4
            and all(1 <= i["potId"] <= 8 for i in c.get("inputs", []))
            for c in shown)
        by_slot = {b["slot"]: b for b in view["buttons"]}
        named = {c["id"]: c for c in view["controls"]}
        nav = [named.get(by_slot[k]["controlId"], {}) for k in (3, 4)]
        # a detail page (shown over the page, its own buttons): no Prev, Next
        buttons = buttons and [c.get("name") for c in nav] == ([None, None] if is_detail
                                                               else ["Prev", "Next"]) and all(
            c["type"] == "pad" and c["hasSwitchCallback"] and c["button"]
            and c["inputs"][0]["potId"] == 8 + c["button"]
            for c in view["controls"] if c["button"])
    check(pages["device"] == "mini" and listed == names and grids and inside and buttons,
          "%s (Mini): pages %s, each the 4 x 2 grid (%s) with at most 8 shown controls on pots "
          "1-8 (%s) and Prev, Next on the context buttons (pots 11, 12, switch callbacks: %s)"
          % (key, listed, grids, inside, buttons))
    return views


def test_sequencer_mini(an, jack, log, work):
    print("-- the Sequencer bank's Mini layouts (anton_source_layout \"mini\")")
    for slot, key in ((MSEQ_SLOT, "Step_Seq"), (MDRUMS_SLOT, "Euclid_Drums")):
        an.source_layout(slot, "mini")
        an.source_load(slot, SEQUENCER / (key + ".eproj"),
                       jackname=SEQ_JACK[slot] if jack else None, timeout_ms=60000)
    views = check_mini_views(an, MSEQ_SLOT, "Step Seq",
                             ["Steps 1-8", "Steps 9-16", "Notes 1-8", "Notes 9-16", "Vel 1-8",
                              "Vel 9-16", "Chance", "Setup", "Step"])
    pads = [c for v in views[:2] for c in v["controls"] if not c["button"] and c["visible"]]
    check([c["id"] for c in pads] == list(range(471, 487))
          and [c["name"] for c in pads] == [str(i) for i in range(1, 17)]
          and all(c["type"] == "pad" and c["mode"] == "momentary" and c["hasSwitchCallback"]
                  for c in pads)
          and [(c["cell"]["row"], c["cell"]["column"]) for c in pads[:8]]
          == [(r, k) for r in (1, 2) for k in range(1, 5)],
          "Step Seq (Mini): Steps 1-8 and 9-16 first, a momentary pad a step (471-486, two rows "
          "of four, switch callbacks)")
    notes = {c["name"]: c for v in views[2:4] for c in v["controls"] if not c["button"]}
    vels = {c["name"]: c for v in views[4:6] for c in v["controls"] if not c["button"]}
    chance = {c["name"]: c for c in views[6]["controls"]}
    setup = {c["name"]: c for c in views[7]["controls"]}
    widget = chance.get("Steps", {})
    check(all(notes.get(str(i), {}).get("hasSwitchCallback") for i in range(1, 17))
          and all(vels.get("Vel %d" % i, {}).get("hasSwitchCallback") for i in range(1, 17))
          and [notes[str(i)]["values"][0]["value"] for i in range(1, 17)] == SEQ_NOTES
          and widget.get("hasPaint") and widget.get("span") == {"columns": 4, "rows": 1}
          and {"Step", "Prob", "Ratch", "Seed"} <= set(chance)
          and {"Length", "Division", "Swing", "Transpose", "Gate", "Channel"} <= set(setup)
          and setup.get("Random", {}).get("type") == "pad"
          and setup["Random"]["hasSwitchCallback"]
          and all(c["name"] == "Multi" and c["mode"] == "toggle"
                  for v in views[:8] for c in v["controls"] if c["button"] == 1)
          and not any(c["visible"] for n, c in {**chance, **setup}.items()
                      if n in ("Probability", "Ratchets", "On")),
          "Step Seq (Mini): the 16 notes and velocities eight a page with switch callbacks, "
          "the notes as the mk2's; Chance its widget over the row, Step, Prob, Ratch, Seed; "
          "Setup; the steps' on, probabilities and ratchets hidden")
    views = check_mini_views(an, MDRUMS_SLOT, "Euclid Drums",
                             ["Kick", "Snare", "Hat", "Perc", "Setup"])
    voices = []
    for view in views[:4]:
        names = {c["name"]: c for c in view["controls"]}
        voices.append(all(names.get(n, {}).get("hasSwitchCallback")
                          for n in ("Hits", "Steps", "Rotate", "Note", "Vel", "Prob"))
                      and names.get("Ring", {}).get("hasPaint")
                      and names.get("Mute", {}).get("button") == 1)
    setup = {c["name"]: c for c in views[4]["controls"]}
    check(all(voices) and {"Division", "Swing", "Channel", "Seed"} <= set(setup)
          and setup.get("Rings", {}).get("hasPaint")
          and setup["Rings"]["span"] == {"columns": 4, "rows": 1},
          "Euclid Drums (Mini): a voice a page (its six knobs with switch callbacks, its ring, "
          "its Mute button), Setup with the four rings: %s" % voices)
    stats = an.stats()["modulation"]
    check(not an.lanes(MSEQ_SLOT) and not an.lanes(MDRUMS_SLOT),
          "the Mini layouts: no lanes, their patterns made (%d in all)" % stats["patterns"])

    if jack:
        # the same notes as the mk2 layout's, on the grid, before anything is changed
        test_sequencer_jack(an, MSEQ_SLOT, MDRUMS_SLOT, 284, "mini")

    print("-- the Mini's pushes and context buttons")
    slot = MSEQ_SLOT
    before = values_of(an, slot, 294)
    push(an, slot, 201, 1)  # Notes 1-8: step 1's knob
    after = values_of(an, slot, 294)
    _, note1 = control_of(an, slot, 201)
    check(before[:4] == [1, 1, 1, 0] and after[:4] == [0, 1, 1, 0]
          and note1["color"] == "5A5A5A",
          "Step Seq: a push on step 1's knob (switch_control) turns it off, its knob grey "
          "(on %s -> %s, %s)" % (before[:4], after[:4], note1["color"]))
    push(an, slot, 220, 4)  # Vel 4 (page 5, not shown): step 4 on
    after = values_of(an, slot, 294)
    _, vel4 = control_of(an, slot, 220)
    check(after[:4] == [0, 1, 1, 1] and vel4["color"] == "F49500",
          "Step Seq: a push on Vel 4 (switch_control, another page) turns step 4 on (%s)"
          % after[:4])
    an.set_value(slot, 288, 8)  # Chance: step 8 selected
    time.sleep(0.3)
    sel = (values_of(an, slot, 289), values_of(an, slot, 293))
    an.set_value(slot, 289, 30)
    an.set_value(slot, 293, 3)
    time.sleep(0.3)
    check(sel == ([50], [1]) and values_of(an, slot, 291)[7] == 30
          and values_of(an, slot, 292)[7] == 3,
          "Step Seq: Chance's Prob and Ratch are the selected step's (step 8: %s), turned "
          "they are its (%s, %s)" % (sel, values_of(an, slot, 291)[7],
                                     values_of(an, slot, 292)[7]))
    push(an, slot, 288, 5)  # a push on Step: step 8 off
    check(values_of(an, slot, 294)[7] == 0, "Step Seq: a push on Step turns step 8 off")
    an.set_value(slot, 289, 50)
    an.set_value(slot, 293, 1)
    push(an, slot, 288, 5)
    an.set_value(slot, 288, 1)
    time.sleep(0.3)
    old = [values_of(an, slot, 201 + i)[0] for i in range(16)]
    push(an, slot, 297, 7)  # Random: the pad on Setup, its knob pushed
    new = [values_of(an, slot, 201 + i)[0] for i in range(16)]
    root = min(old) - min(old) % 12
    scale = {root + d for d in (0, 3, 5, 7, 10, 12, 15, 17, 19, 22)}
    press(an, slot, 297)  # pressed as a pad
    again = [values_of(an, slot, 201 + i)[0] for i in range(16)]
    check(new != old and set(new) <= scale and again != new and set(again) <= scale,
          "Step Seq: Random (Setup's pad, pushed, pressed) new notes, a minor pentatonic from "
          "%d (%s)" % (root, new))
    press(an, slot, 301)  # Clear pressed as a pad (page 1's)
    cleared = values_of(an, slot, 294)
    push(an, slot, 305, 10)  # Clear pushed (page 2's): all on again
    check(cleared == [0] * 16 and values_of(an, slot, 294) == [1] * 16,
          "Step Seq: Clear (a pad pressed) every step off, pushed again every step on")
    for i, n in enumerate(SEQ_NOTES):
        an.set_value(slot, 201 + i, n)
    for i in (3, 11):
        push(an, slot, 201 + i, 1 + i % 8 if i < 8 else 1 + (i - 8))
    turned = [an.pages(slot)["current"]]
    push(an, slot, pot=12)  # Next
    turned.append(an.pages(slot)["current"])
    press(an, slot, 307)  # page 2's Next, as a pad
    turned.append(an.pages(slot)["current"])
    push(an, slot, 310, 11)  # page 3's Prev
    turned.append(an.pages(slot)["current"])
    push(an, slot, 306, 11)  # page 2's Prev
    turned.append(an.pages(slot)["current"])
    push(an, slot, 302, 11)  # page 1's Prev: round to the last
    turned.append(an.pages(slot)["current"])
    check(turned == [1, 2, 3, 2, 1, 8] and values_of(an, slot, 294)
          == [0 if i in SEQ_OFF else 1 for i in range(16)],
          "Step Seq: Next and Prev (pushed, pressed) turn the pages, round: %s" % turned)

    # a state saved under the Mini layout comes back as the Mini's (it
    # carries its converted preset), with the values the pushes set
    push(an, slot, 201, 1)
    on = values_of(an, slot, 294)
    state = work / "step-seq-mini.json"
    an.state_get(slot, str(state))
    an.state_set(11, str(state), timeout_ms=60000)
    time.sleep(0.3)
    check(an.pages(11)["device"] == "mini" and on[0] == 0 and values_of(an, 11, 294) == on
          and values_of(an, 11, 201) == values_of(an, slot, 201),
          "Step Seq (Mini): a state saved and restored into another slot is the Mini's, its "
          "steps' on and notes kept (%s)" % values_of(an, 11, 294)[:4])
    an.source_unload(11, timeout_ms=30000)
    push(an, slot, 201, 1)

    slot = MDRUMS_SLOT
    muted = []
    push(an, slot, pot=2)  # Kick's Steps knob
    muted.append(values_of(an, slot, 300)[0])
    push(an, slot, 214, 2)  # Hat's Steps knob (page 3)
    muted.append(values_of(an, slot, 308)[0])
    push(an, slot, 300, 9)  # Kick's Mute button pushed: plays again
    muted.append(values_of(an, slot, 300)[0])
    an.set_value(slot, 308, 0)  # Hat's Mute as a pad
    time.sleep(0.25)
    muted.append(values_of(an, slot, 308)[0])
    push(an, slot, pot=12)
    check(muted == [1, 1, 0, 0] and an.pages(slot)["current"] == 2,
          "Euclid Drums: a push on a voice's knob mutes it (its Mute pad shows it), its Mute "
          "button pushed or pressed lets it play again; Next: %s" % muted)

    for slot, widget, key in ((MSEQ_SLOT, 290, "Step Seq"), (MDRUMS_SLOT, 241, "Kick's ring"),
                              (MDRUMS_SLOT, 245, "the rings")):
        an.widget_watch(slot, widget, True)
        an.request_paint(slot, widget)
        time.sleep(0.3)
        data, generation = an.widget_frame(slot, widget)
        decoded = anton_widget.decode(data) if data else None
        ops = decoded.ops if decoded else []
        texts = [op.fields.get("text", "") for op in ops if op.name == "text"]
        check(generation >= 1 and len(ops) > 20 and texts,
              "Mini %s: its widget recorded (%d ops, %s)" % (key, len(ops), texts[:2]))
        an.widget_watch(slot, widget, False)
    stats = an.stats()
    check(stats["widgets"]["impure"]["total"] == 0,
          "paint purity: no impure call (%s)" % stats["widgets"]["impure"]["byApi"])
    errors = [t for level, _, t in log.take() if level == z.ANTON_LOG_ERROR]
    check(not errors, "no error lines in the log: %s" % errors[:3])


# Step Seq's step details (docs/native-sequencer-plan.md §8, S1b-2): a copy
# of the preset with a probe at the end of its script (the chunk's locals in
# reach), which logs the pattern's steps (p:get) and the notes p:render
# gives each step whenever they change
DETAIL_SLOTS = {"mk2": 20, "mini": 21}
DETAIL_JACK = "anton-pt-seqd"
DETAIL_PAGE = {"mk2": 5, "mini": 9}
# the detail's controls: mk2 ids (the Mini's + 200; its Multi, Close 332, 333)
DNOTE, DVEL, DGATE, DPROB, DRATCH, DMICRO, DTIE, MULTI, CLOSE, DSTEP = range(190, 200)
PROBE = """
-- presets_test.py's probe: each step of the pattern and the note p:render
-- gives it, logged (a line a step) when it changes
local probeLast = {}
local probeTick = timer.onTick
function timer.onTick()
    probeTick()
    if pat == nil then
        return
    end
    local notes = {}
    for _, e in ipairs(pat:render(1, 16, 120)) do
        if e.velocity > 0 and notes[e.step] == nil then
            notes[e.step] = e.note
        end
    end
    for i = 1, 16 do
        local s = pat:get(i)
        local line = string.format("%d/%d/%.2f/%.2f/%d/%.2f/%s/%s/%s", s.note, s.velocity,
                                   s.gate, s.probability, s.ratchet, s.offset, tostring(s.tie),
                                   tostring(s.active), tostring(notes[i] or "-"))
        if line ~= probeLast[i] then
            probeLast[i] = line
            print("probe " .. i .. " " .. line)
        end
    end
end
"""


def probe_steps(log, wait=0.4):
    """the pattern as the probe logged it: [{note, velocity, gate,
    probability, ratchet, offset, tie, active, played}] a step"""
    time.sleep(wait)
    steps = [None] * 16
    for _, _, t in log.take():
        if "lua: probe " in t:
            i, part = t.split("lua: probe ", 1)[1].split()
            n, v, g, pr, r, o, tie, a, note = part.split("/")
            steps[int(i) - 1] = {"note": int(n), "velocity": int(v), "gate": float(g),
                                 "probability": float(pr), "ratchet": int(r),
                                 "offset": float(o), "tie": tie == "true", "active": a == "true",
                                 "played": None if note == "-" else int(note)}
    return steps if all(steps) else []


def detail_controls(an, slot, layout):
    """the detail page's controls by parameter (190-199): (value, text)"""
    out = {}
    for c in an.page_view(slot, DETAIL_PAGE[layout])["controls"]:
        if c["values"] and c["id"] != 99:
            number = c["id"] - (200 if layout == "mini" and c["id"] >= 390 else 0)
            number = {332: MULTI, 333: CLOSE}.get(number, number)
            out[number] = (c["values"][0]["value"], c["values"][0]["text"])
    return out


def marked_steps(an, slot, widget):
    """the steps the widget marks (a 2 pixel bar under the note's name)"""
    an.widget_watch(slot, widget, True)
    an.request_paint(slot, widget)
    time.sleep(0.3)
    data, _ = an.widget_frame(slot, widget)
    an.widget_watch(slot, widget, False)
    if not data:
        return None
    decoded = anton_widget.decode(data)
    cell = (decoded.width - 8) / 16
    return sorted(set(int(round((op.fields["x"] - 4) / cell)) + 1 for op in decoded.ops
                      if op.name == "fillRect" and op.fields["h"] == 2
                      and op.fields["y"] == decoded.height - 4))


def overlay_events(an, slot, seconds=0.6):
    time.sleep(seconds)
    return [(e[2], e[3]) for e in an.read_view()[0]
            if e[0] == slot and e[1] == z.ANTON_VIEW_OVERLAY]


def step_value(an, slot, control):
    return values_of(an, slot, control)[0]


def test_step_details(an, jack, log, work):
    print("-- Step Seq's step details: the widget's touches, the detail page (both layouts)")
    project = json.loads((SEQUENCER / "Step_Seq.eproj").read_text(encoding="utf-8"))
    project["lua"] += PROBE
    path = work / "Step_Seq-probe.eproj"
    path.write_text(json.dumps(project), encoding="utf-8")
    for layout, slot in DETAIL_SLOTS.items():
        an.source_layout(slot, layout)
        an.source_load(slot, path, timeout_ms=60000,
                       jackname=DETAIL_JACK if jack and layout == "mk2" else None)
    time.sleep(0.5)
    log.take()
    an.read_view()

    # --- the mk2 layout: the widget's touches ---
    slot = DETAIL_SLOTS["mk2"]
    listed = {p["name"]: p for p in an.pages(slot)["pages"]}
    detail = an.page_view(slot, 5)
    names = {c["name"]: c for c in detail["controls"]}
    widget = next(c for c in an.page_view(slot, 2)["controls"] if c["id"] == 90)
    check(listed["Step"].get("detail") is True
          and all(listed[n].get("detail") is None
                  for n in ("Steps", "Notes", "Velocity", "Chance"))
          and {"Note", "Velocity", "Gate", "Probability", "Ratchet", "Micro", "Tie", "Step",
               "Multi", "Close", "Steps"} == set(names)
          and widget["hasTouchCallback"] and names["Steps"]["hasTouchCallback"]
          and names["Steps"]["cell"]["row"] == 4
          and all(names[n]["cell"]["row"] in (5, 6) for n in ("Note", "Micro", "Tie", "Close")),
          "Step Seq: the detail page Step (\"detail\": true), the widget again in row 4, its "
          "controls in rows 5-6; the widgets have their touch callbacks")
    width = widget["bounds"][2]

    def touch(i, kind, control=90):
        x = 4 + (i - 0.5) * (width - 8) / 16
        events = {"tap": (z.ANTON_TOUCH_DOWN, z.ANTON_TOUCH_UP, z.ANTON_TOUCH_CLICK),
                  "long": (z.ANTON_TOUCH_DOWN, z.ANTON_TOUCH_LONG, z.ANTON_TOUCH_UP)}[kind]
        for e in events:
            an.touch_control(slot, control, e, x, 30)
        time.sleep(0.3)

    before = step_value(an, slot, 34)
    touch(2, "tap")
    after = step_value(an, slot, 34)
    steps = probe_steps(log)
    touch(2, "tap")
    check(before == 1 and after == 0 and steps and not steps[1]["active"]
          and step_value(an, slot, 34) == 1 and not overlay_events(an, slot, 0.2)
          and an.page_view(slot, 0)["overlay"] is None,
          "Step Seq: a tap (CLICK) on step 2 toggles it (on %s -> %s -> %s, the pattern's step "
          "inactive), no detail" % (before, after, step_value(an, slot, 34)))
    touch(3, "long")
    events = overlay_events(an, slot)
    overlay = an.page_view(slot, 0)["overlay"]
    values = detail_controls(an, slot, "mk2")
    check(events == [(5, 1)] and overlay and overlay["page"] == 5
          and overlay["controlSetId"] == 3 and values[DNOTE] == (48, "C3")
          and values[DSTEP] == (3, "3") and step_value(an, slot, 35) == 1
          and marked_steps(an, slot, 90) == [3] and marked_steps(an, slot, 99) == [3],
          "Step Seq: a long press (LONG) on step 3 opens the detail (ANTON_VIEW_OVERLAY %s, "
          "overlay %s), step 3 selected and marked, its values loaded (Note %s, Step %s), "
          "not toggled" % (events, overlay and (overlay["page"], overlay["cell"],
                                                overlay["span"]),
                           values[DNOTE], values[DSTEP]))
    knobs = {k["potId"]: k["controlId"] for k in an.page_view(slot, 5)["knobs"] if k["controlId"]}
    page_knobs = [k for k in an.page_view(slot, 0)["knobs"] if k["controlId"]]
    an.turn_pot(slot, 1, 2, z.ANTON_POT_KNOB_STEPS)
    time.sleep(0.3)
    steps = probe_steps(log)
    check(knobs == {1: DNOTE, 2: DVEL, 3: DGATE, 4: DPROB, 5: DRATCH, 6: DMICRO, 7: DTIE,
                    8: DSTEP, 11: MULTI, 12: CLOSE} and not page_knobs
          and step_value(an, slot, 3) > 48 and steps
          and steps[2]["note"] == steps[2]["played"] == step_value(an, slot, 3)
          and step_value(an, slot, 1) == 36,
          "Step Seq: the knobs are the detail's while it shows (%s); knob 1 turns step 3's "
          "note to %s (the pattern's step %s, p:render plays %s), step 1's unchanged"
          % (knobs, step_value(an, slot, 3), steps and steps[2]["note"],
             steps and steps[2]["played"]))
    touch(5, "tap")
    values = detail_controls(an, slot, "mk2")
    check(values[DNOTE] == (39, "D#2") and values[DVEL] == (120, "120")
          and values[DSTEP] == (5, "5") and marked_steps(an, slot, 90) == [5]
          and step_value(an, slot, 37) == 1 and an.page_view(slot, 0)["overlay"],
          "Step Seq: a tap on step 5 while the detail shows selects it (Note %s, Velocity %s, "
          "Step %s; not toggled)" % (values[DNOTE], values[DVEL], values[DSTEP]))
    an.set_value(slot, MULTI, 1)
    time.sleep(0.3)
    touch(7, "tap")
    values = detail_controls(an, slot, "mk2")
    check(marked_steps(an, slot, 90) == [5, 7] and values[DNOTE][1] == "mixed"
          and values[DVEL][1] == "mixed" and values[DPROB][1] == "100%"
          and values[DGATE][1] == "Pat 50%" and values[DSTEP][1] == "7 (2 sel)",
          "Step Seq: Multi on, a tap on step 7 adds it (marked %s); \"mixed\" where they "
          "differ (Note %r, Velocity %r), the shared values shown (Probability %r, Gate %r), "
          "Step %r" % (marked_steps(an, slot, 90), values[DNOTE][1], values[DVEL][1],
                       values[DPROB][1], values[DGATE][1], values[DSTEP][1]))
    # an edit: absolute, on every selected step, in the pattern at once
    for number, value in ((DNOTE, 60), (DVEL, 90), (DGATE, 80), (DRATCH, 2), (DMICRO, -20)):
        an.set_value(slot, number, value)
    time.sleep(0.3)
    steps = probe_steps(log)
    values = detail_controls(an, slot, "mk2")
    want = {"note": 60, "velocity": 90, "gate": 0.8, "probability": 1.0, "ratchet": 2,
            "offset": -0.2, "tie": False, "active": True}
    got = [{k: steps[i][k] for k in want} for i in (4, 6)] if steps else []
    check(got == [want, want] and steps[5]["note"] == SEQ_NOTES[5]
          and steps[5]["gate"] == 0.5 and steps[4]["played"] == 60
          and [step_value(an, slot, c) for c in (5, 7, 21, 23)] == [60, 60, 90, 90]
          and values[DNOTE][1] == "C4" and values[DVEL][1] == "90"
          and values[DGATE][1] == "80%" and values[DMICRO][1] == "-20%",
          "Step Seq: Note, Velocity, Gate, Ratchet, Micro set on steps 5 and 7 "
          "(the pattern's steps %s; step 6 as it was; the Notes and Velocity pages' values "
          "theirs), shown no longer mixed (%s)" % (got, [values[n][1] for n in (DNOTE, DVEL)]))
    if jack:
        test_detail_jack(an, steps)
    an.set_value(slot, DPROB, 70)
    time.sleep(0.3)
    steps = probe_steps(log)
    check(steps and steps[4]["probability"] == steps[6]["probability"] == 0.7
          and steps[5]["probability"] == 1.0
          and detail_controls(an, slot, "mk2")[DPROB][1] == "70%",
          "Step Seq: Probability 70%% set on both (the pattern's %s)"
          % (steps and [steps[i]["probability"] for i in (4, 5, 6)]))
    an.set_value(slot, DTIE, 1)
    time.sleep(0.3)
    steps = probe_steps(log)
    stores = values_of(an, slot, 95)
    check(steps and steps[4]["tie"] and steps[6]["tie"] and not steps[5]["tie"]
          and steps[4]["gate"] == 0.8 and stores[4] == stores[6] == 128 + 80,
          "Step Seq: Tie on for both (the pattern's ties %s, the gates kept; stored %s)"
          % (steps and [steps[i]["tie"] for i in (4, 5, 6)], stores[4:7]))
    touch(5, "tap")
    values = detail_controls(an, slot, "mk2")
    marked = marked_steps(an, slot, 90)
    touch(7, "tap")  # the last one stays
    check(marked == [7] and values[DNOTE] == (60, "C4") and values[DSTEP][1] == "5 (1 sel)"
          and marked_steps(an, slot, 90) == [7],
          "Step Seq: Multi on, a tap on a selected step removes it (%s; Step %r), the last "
          "one stays" % (marked, values[DSTEP][1]))
    touch(9, "tap", control=99)  # the panel's own widget: adds step 9
    marked = marked_steps(an, slot, 99)
    an.set_value(slot, MULTI, 0)
    time.sleep(0.3)
    touch(1, "tap", control=99)
    check(marked == [7, 9] and marked_steps(an, slot, 99) == [1],
          "Step Seq: the panel's widget takes the taps as the page's (added: %s); Multi off, "
          "a tap selects one step again" % marked)

    # every close clears the selection: Close, the host's back button
    for how in ("Close", "anton_detail_close"):
        an.read_view()
        if how == "Close":
            an.set_value(slot, CLOSE, 1)
            time.sleep(0.15)
            an.set_value(slot, CLOSE, 0)
        else:
            an.detail_close(slot)
        events = overlay_events(an, slot)
        marked = marked_steps(an, slot, 90)
        before = step_value(an, slot, 36)
        touch(4, "tap")
        check(events == [(5, 0)] and an.page_view(slot, 0)["overlay"] is None
              and marked == [] and before == 0 and step_value(an, slot, 36) == 1,
              "Step Seq: closed by %s (%s): the selection cleared (marked %s), a tap toggles "
              "again (step 4 %s -> %s)" % (how, events, marked, before,
                                           step_value(an, slot, 36)))
        touch(4, "tap")
        touch(6, "long")
        check(overlay_events(an, slot) == [(5, 1)] and marked_steps(an, slot, 90) == [6],
              "Step Seq: opened again on step 6, only it selected")
    an.detail_close(slot)
    overlay_events(an, slot)

    # --- the Mini: a held push on a step's knob ---
    slot = DETAIL_SLOTS["mini"]
    an.read_view()
    an.switch_control(slot, 202, 2, True)  # Notes 1-8: step 2's knob held
    time.sleep(0.8)
    events = overlay_events(an, slot, 0.1)
    an.switch_control(slot, 202, 2, False)
    time.sleep(0.3)
    values = detail_controls(an, slot, "mini")
    knobs = {k["potId"]: k["controlId"] for k in an.page_view(slot, 9)["knobs"]
             if k["controlId"]}
    check(events == [(9, 1)] and values_of(an, slot, 294)[1] == 1
          and values[DNOTE] == (36, "C2") and values[DSTEP] == (2, "2")
          and knobs == {1: 390, 2: 391, 3: 392, 4: 393, 5: 394, 6: 395, 7: 396, 8: 399,
                        9: 332, 10: 333}
          and marked_steps(an, slot, 290) == [2],
          "Step Seq (Mini): a push held on step 2's knob opens the detail (%s), step 2 "
          "selected and not toggled; the knobs and buttons the detail's: %s" % (events, knobs))
    an.turn_pot(slot, 2, -5, z.ANTON_POT_KNOB_STEPS)  # Vel
    time.sleep(0.3)
    vel = step_value(an, slot, 218)
    an.switch_pot(slot, 9, True)  # Multi
    an.switch_pot(slot, 9, False)
    time.sleep(0.3)
    an.set_value(slot, 399, 3)  # Step: the cursor on 3
    time.sleep(0.3)
    cursor = marked_steps(an, slot, 290)
    an.switch_pot(slot, 8, True)  # a push on Step: 3 added
    an.switch_pot(slot, 8, False)
    time.sleep(0.3)
    values = detail_controls(an, slot, "mini")
    marked = marked_steps(an, slot, 290)
    an.set_value(slot, 391, 77)
    time.sleep(0.3)
    steps = probe_steps(log)
    check(vel < 100 and cursor == [2] and values[MULTI][0] == 1 and marked == [2, 3]
          and values[DNOTE][1] == "mixed" and steps and steps[1]["velocity"] == 77
          and steps[2]["velocity"] == 77 and step_value(an, slot, 218) == 77
          and step_value(an, slot, 219) == 77,
          "Step Seq (Mini): knob 2 turns step 2's velocity (%s); Multi pushed on, Step turned "
          "to 3 (the selection kept: %s) and pushed: 3 added (%s, Note %r); Vel set on both "
          "(the pattern's %s)" % (vel, cursor, marked, values[DNOTE][1],
                                  steps and [steps[i]["velocity"] for i in (1, 2)]))
    an.switch_pot(slot, 7, True)  # Tie pushed
    an.switch_pot(slot, 7, False)
    time.sleep(0.3)
    an.switch_pot(slot, 8, True)  # Step pushed again: 3 removed
    an.switch_pot(slot, 8, False)
    time.sleep(0.4)
    steps = probe_steps(log)
    check(marked_steps(an, slot, 290) == [2] and steps and steps[1]["tie"]
          and steps[2]["tie"],
          "Step Seq (Mini): Tie pushed on (both tied), Step pushed again removes 3")
    an.switch_pot(slot, 9, True)  # Multi off
    an.switch_pot(slot, 9, False)
    # the closes: Close pushed, pressed as a pad, the host's back, a page switch
    CLOSES = {"pushed": "Close pushed", "pressed": "Close pressed as a pad",
              "back": "anton_detail_close", "page": "a page switch (Next pushed)"}
    for how in ("pushed", "pressed", "back", "page"):
        if how == "pushed":
            an.switch_pot(slot, 10, True)
            an.switch_pot(slot, 10, False)
        elif how == "pressed":
            an.set_value(slot, 333, 1)
            time.sleep(0.15)
            an.set_value(slot, 333, 0)
        elif how == "back":
            an.detail_close(slot)
        else:
            an.switch_control(slot, 303, 12, True)  # page 1's Next
            an.switch_control(slot, 303, 12, False)
        events = overlay_events(an, slot)
        marked = marked_steps(an, slot, 290)
        check(events[:1] == [(9, 0)] and an.page_view(slot, 0)["overlay"] is None
              and marked == [1],
              "Step Seq (Mini): %s closes the detail (%s), the selection cleared "
              "(marked %s: Chance's step 1 again)" % (CLOSES[how], events, marked))
        an.read_view()
        an.set_value(slot, 288, 4)  # Chance's Step: the held push on Step opens step 4
        time.sleep(0.3)
        an.switch_control(slot, 288, 5, True)
        time.sleep(0.8)
        an.switch_control(slot, 288, 5, False)
        time.sleep(0.3)
        events = overlay_events(an, slot, 0.1)
        marked = marked_steps(an, slot, 290)
        check(events == [(9, 1)] and marked == [4] and values_of(an, slot, 294)[3] == 0,
              "Step Seq (Mini): a push held on Chance's Step opens step 4's detail, only it "
              "selected, not toggled (%s, marked %s)" % (events, marked))
        an.set_value(slot, 288, 1)
        time.sleep(0.3)
    an.detail_close(slot)
    overlay_events(an, slot)
    push(an, slot, 201, 1)  # a short push still toggles step 1 (when let go)
    toggled = values_of(an, slot, 294)[0]
    push(an, slot, 201, 1)
    events = overlay_events(an, slot, 0.2)
    check(toggled == 0 and values_of(an, slot, 294)[0] == 1 and not events,
          "Step Seq (Mini): a short push toggles the step (off, on again), no detail (%s, %s, "
          "%s)" % (toggled, values_of(an, slot, 294)[0], events))

    # without the extension (a unit: no pages.showDetail): a tap toggles, a
    # long press does nothing, a push on the Mini toggles at once
    for layout, slot in DETAIL_SLOTS.items():
        unit = json.loads(json.dumps(project))
        unit["lua"] = "pages.showDetail = nil\n" + unit["lua"]
        path = work / "Step_Seq-unit.eproj"
        path.write_text(json.dumps(unit), encoding="utf-8")
        an.source_layout(slot, layout)
        an.source_load(slot, path, timeout_ms=60000)
        time.sleep(0.3)
        an.read_view()
        if layout == "mk2":
            touch(2, "tap")
            toggled = step_value(an, slot, 34)
            touch(2, "long")
            kept = step_value(an, slot, 34)
        else:
            an.switch_pot(slot, 2, True)
            time.sleep(0.2)
            toggled = values_of(an, slot, 294)[1]
            time.sleep(0.6)
            an.switch_pot(slot, 2, False)
            time.sleep(0.2)
            kept = values_of(an, slot, 294)[1]
        check(toggled == 0 and kept == 0 and not overlay_events(an, slot, 0.3)
              and an.page_view(slot, 0)["overlay"] is None,
              "Step Seq (%s) without pages.showDetail: %s toggles step 2, a long one opens "
              "nothing" % (layout, "a tap" if layout == "mk2" else "a push (at once)"))

    stats = an.stats()
    check(stats["widgets"]["impure"]["total"] == 0,
          "paint purity: no impure call (%s)" % stats["widgets"]["impure"]["byApi"])
    errors = [t for level, _, t in log.take() if level == z.ANTON_LOG_ERROR]
    lua = [t for _, _, t in log.lines if "lua" in t.lower() and ("error" in t.lower()
                                                                  or "attempt" in t)]
    check(not errors and not lua, "no error lines, no Lua error: %s" % (errors + lua)[:3])
    for slot in DETAIL_SLOTS.values():
        an.source_unload(slot, timeout_ms=30000)


def test_detail_jack(an, steps):
    """the notes played after a detail edit (steps 5 and 7 note 60, micro
    timing -0.2): each step's note the pattern's, 60 on steps 5 and 7"""
    master = jacktest(DETAIL_JACK, "--master", 120, "0.2:locate=0", "0.5:start", seconds=3.0)
    rate, events = jack_events(master)
    seq = note_ons(events, 1)
    _, latency = grid_offsets([f for f, _ in seq], rate, 120, 0.125, 0.25)
    lb = latency / 1000 * 2
    by_step, wrong = {}, []
    for f, n in seq:
        position = (f / rate * 2 - lb) / 0.25
        k = int(round(position))
        if abs(position - k) > 0.3:
            continue  # a ratchet's second note
        step = k % 16
        by_step.setdefault(step, set()).add(n)
        if steps[step]["active"] and n != steps[step]["note"]:
            wrong.append((k, n))
    check(len(seq) >= 10 and by_step.get(4) == {60} and by_step.get(6) == {60} and not wrong,
          "Step Seq (JACK): the edited steps 5 and 7 play note 60, the others their notes "
          "(%d note ons, wrong %s)" % (len(seq), wrong[:4]))


# Step Seq's Steps pages: step i's pad (momentary) and where the steps' on
# is kept (the mk2's On pads 33-48 on Velocity; the Mini's hidden On store)
PADS = {"mk2": 171, "mini": 471}
PAD_PAGES = {"mk2": (1,), "mini": (1, 2)}
PAD_ON, PAD_OFF, PAD_PAST, PAD_SELECTED = "F49500", "5A5A5A", "262626", "03A598"
LENGTH_CONTROL = {"mk2": 81, "mini": 281}
MULTI_CONTROL = {"mk2": MULTI, "mini": 332}
WIDGET = {"mk2": 90, "mini": 290}


def pad_colors(an, slot, layout):
    """the steps' pads' colours, as the page views show them"""
    colors = {}
    for page in PAD_PAGES[layout]:
        for c in an.page_view(slot, page)["controls"]:
            if PADS[layout] <= c["id"] < PADS[layout] + 16:
                colors[c["id"] - PADS[layout]] = c["color"]
    return [colors.get(i) for i in range(16)]


def steps_on(an, slot, layout):
    """the steps' on (1) or off (0)"""
    if layout == "mini":
        return values_of(an, slot, 294)
    view = an.page_view(slot, 3)
    on = {c["id"]: c["values"][0]["value"] for c in view["controls"] if 33 <= c["id"] <= 48}
    return [on[33 + i] for i in range(16)]


def colors_of(on, length=16):
    return [PAD_PAST if i >= length else (PAD_ON if o else PAD_OFF) for i, o in enumerate(on)]


def view_events(an, slot, kind, seconds=0.4):
    time.sleep(seconds)
    return [(e[2], e[3]) for e in an.read_view()[0] if e[0] == slot and e[1] == kind]


def test_step_pads(an, jack, log, work):
    print("-- Step Seq's Steps pages: a pad a step (tap, hold, the detail's selection, the "
          "colours in the page view)")
    path = work / "Step_Seq-probe.eproj"
    for layout, slot in DETAIL_SLOTS.items():
        an.source_layout(slot, layout)
        an.source_load(slot, path, timeout_ms=60000,
                       jackname=DETAIL_JACK if jack and layout == "mk2" else None)
    time.sleep(0.5)
    log.take()
    for layout, slot in DETAIL_SLOTS.items():
        base, page = PADS[layout], DETAIL_PAGE[layout]
        name = "Step Seq (%s)" % layout

        def pad(i):
            return base + i - 1

        an.read_view()
        on = steps_on(an, slot, layout)
        check(on == [0 if i in SEQ_OFF else 1 for i in range(16)]
              and pad_colors(an, slot, layout) == colors_of(on),
              "%s: the pads' colours in the page view are the steps' state (on %s, off %s): "
              "%s" % (name, PAD_ON, PAD_OFF, pad_colors(an, slot, layout)))
        # a tap (pressed, let go 0.15 s later) toggles; the pad's colour follows
        press(an, slot, pad(2))
        off = steps_on(an, slot, layout)[1]
        colors = pad_colors(an, slot, layout)
        steps = probe_steps(log)
        changed = view_events(an, slot, z.ANTON_VIEW_CHANGED, 0.3)
        check(off == 0 and colors[1] == PAD_OFF and steps and not steps[1]["active"]
              and (1, 0) in changed and not overlay_events(an, slot, 0.1)
              and values_of(an, slot, pad(2)) == [0],
              "%s: a tap on pad 2 (anton_set_value 1, then 0) turns step 2 off (the pattern's "
              "step inactive), its pad grey, ANTON_VIEW_CHANGED for page 1 (%s); no detail"
              % (name, changed))
        # pressed and let go at once (the value functions see only the 0): a tap too
        an.set_value(slot, pad(2), 1)
        an.set_value(slot, pad(2), 0)
        time.sleep(0.3)
        check(steps_on(an, slot, layout)[1] == 1 and pad_colors(an, slot, layout)[1] == PAD_ON,
              "%s: a press let go at once toggles step 2 on again" % name)
        # past the length: dark
        an.set_value(slot, LENGTH_CONTROL[layout], 12)
        time.sleep(0.3)
        past = pad_colors(an, slot, layout)
        an.set_value(slot, LENGTH_CONTROL[layout], 16)
        time.sleep(0.3)
        check(past == colors_of(on, 12) and pad_colors(an, slot, layout) == colors_of(on),
              "%s: Length 12: pads 13-16 dark (%s), 16 again: as before" % (name, PAD_PAST))
        # held 500 ms: the detail with that step selected, not toggled
        an.read_view()
        an.set_value(slot, pad(3), 1)
        time.sleep(0.8)
        events = overlay_events(an, slot, 0.1)
        released = values_of(an, slot, pad(3))
        an.set_value(slot, pad(3), 0)
        time.sleep(0.3)
        values = detail_controls(an, slot, layout)
        overlay = an.page_view(slot, 0)["overlay"]
        colors = pad_colors(an, slot, layout)
        check(events == [(page, 1)] and overlay and overlay["page"] == page
              and values[DSTEP] == (3, "3") and steps_on(an, slot, layout)[2] == 1
              and released == [0] and marked_steps(an, slot, WIDGET[layout]) == [3]
              and colors[2] == PAD_SELECTED and colors[0] == PAD_ON,
              "%s: pad 3 held opens the detail (%s) with step 3 selected (Step %s, marked, its "
              "pad %s), not toggled; the pad let go by the script (%s)"
              % (name, events, values[DSTEP], colors[2], released))
        if layout == "mk2":
            rows = [c["cell"]["row"] for c in an.page_view(slot, 1)["controls"]
                    if base <= c["id"] < base + 16]
            check(overlay["cell"]["row"] > max(rows) and overlay["cell"]["row"] == 4
                  and overlay["span"]["rows"] == 3,
                  "%s: the panel (rows %d-%d) leaves the pads (rows 1-%d) uncovered"
                  % (name, overlay["cell"]["row"],
                     overlay["cell"]["row"] + overlay["span"]["rows"] - 1, max(rows)))
        # while it shows: a press selects (Multi on: adds, removes), the detail stays
        an.read_view()
        press(an, slot, pad(5))
        values = detail_controls(an, slot, layout)
        check(values[DSTEP] == (5, "5") and marked_steps(an, slot, WIDGET[layout]) == [5]
              and steps_on(an, slot, layout)[4] == 1 and an.page_view(slot, 0)["overlay"]
              and not overlay_events(an, slot, 0.1),
              "%s: pad 5 pressed while the detail shows selects step 5 (Step %s), not toggled; "
              "the detail stays open" % (name, values[DSTEP]))
        an.set_value(slot, MULTI_CONTROL[layout], 1)
        time.sleep(0.3)
        press(an, slot, pad(7))
        added = marked_steps(an, slot, WIDGET[layout])
        colors = pad_colors(an, slot, layout)
        press(an, slot, pad(5))
        check(added == [5, 7] and colors[4] == colors[6] == PAD_SELECTED
              and colors[5] == PAD_ON and marked_steps(an, slot, WIDGET[layout]) == [7]
              and steps_on(an, slot, layout)[4] == steps_on(an, slot, layout)[6] == 1,
              "%s: Multi on, pad 7 adds step 7 (%s, their pads %s), pad 5 removes 5"
              % (name, added, colors[4]))
        an.set_value(slot, MULTI_CONTROL[layout], 0)
        time.sleep(0.2)
        an.detail_close(slot)
        events = overlay_events(an, slot)
        press(an, slot, pad(7))
        check(events == [(page, 0)] and pad_colors(an, slot, layout)
              == colors_of([0 if i in SEQ_OFF or i == 6 else 1 for i in range(16)]),
              "%s: closed, the pads show the steps again; a tap toggles (step 7 off)" % name)
        press(an, slot, pad(7))
        # a state restored (step 2 off, Length 12) into another slot: the
        # pads' colours are the restored steps' from the start
        press(an, slot, pad(2))
        an.set_value(slot, LENGTH_CONTROL[layout], 12)
        time.sleep(0.3)
        state = work / ("step-seq-pads-%s.json" % layout)
        an.state_get(slot, str(state))
        an.source_layout(11, layout)
        an.state_set(11, str(state), timeout_ms=60000)
        time.sleep(0.5)
        restored = pad_colors(an, 11, layout)
        want = colors_of([0 if i in SEQ_OFF or i == 1 else 1 for i in range(16)], 12)
        an.source_unload(11, timeout_ms=30000)
        press(an, slot, pad(2))
        an.set_value(slot, LENGTH_CONTROL[layout], 16)
        time.sleep(0.3)
        check(restored == want and steps_on(an, slot, layout)[1] == 1,
              "%s: a state restored (step 2 off, Length 12) shows its steps on the pads at "
              "once: %s" % (name, restored))
        if layout == "mini":
            # the Mini's push on a pad's knob: as a press of the pad
            push(an, slot, pad(2), 2)
            pushed = steps_on(an, slot, layout)[1]
            push(an, slot, pad(2), 2)
            check(pushed == 0 and steps_on(an, slot, layout)[1] == 1,
                  "%s: a short push on pad 2's knob toggles step 2 (off, on again)" % name)
            test_mini_multi(an, slot, log)
        if jack and layout == "mk2":
            test_pads_jack(an, slot, pad)

    # without the extension: a tap toggles, a hold does nothing more
    for layout, slot in DETAIL_SLOTS.items():
        an.source_layout(slot, layout)
        an.source_load(slot, work / "Step_Seq-unit.eproj", timeout_ms=60000)
        time.sleep(0.3)
        an.read_view()
        press(an, slot, PADS[layout] + 1)
        toggled = steps_on(an, slot, layout)[1]
        an.set_value(slot, PADS[layout] + 1, 1)
        time.sleep(0.8)
        an.set_value(slot, PADS[layout] + 1, 0)
        time.sleep(0.3)
        check(toggled == 0 and steps_on(an, slot, layout)[1] == 1
              and not overlay_events(an, slot, 0.2),
              "Step Seq (%s) without pages.showDetail: a pad toggles step 2, held as well, no "
              "detail" % layout)

    stats = an.stats()
    check(stats["widgets"]["impure"]["total"] == 0,
          "paint purity: no impure call (%s)" % stats["widgets"]["impure"]["byApi"])
    errors = [t for level, _, t in log.take() if level == z.ANTON_LOG_ERROR]
    lua = [t for _, _, t in log.lines if "lua" in t.lower() and ("error" in t.lower()
                                                                  or "attempt" in t)]
    check(not errors and not lua, "no error lines, no Lua error: %s" % (errors + lua)[:3])
    for slot in DETAIL_SLOTS.values():
        an.source_unload(slot, timeout_ms=30000)


# a page to be current that is not the Steps page; a step's On (control,
# value id, the on value) set by anton_set_value there; the pages whose
# views then change besides the current one
PAGES_CURRENT = {"mk2": 2, "mini": 3}
PAGES_ON = {"mk2": lambda i: (33 + i, "value"), "mini": lambda i: (294, "on%d" % (i + 1))}
PAGES_CHANGED = {"mk2": [1], "mini": [1, 5]}
PAGES_PAD = {"mk2": 171, "mini": 471}


def test_step_pads_pages(an, log, work):
    """API next (push-based view events): a pad pressed by anton_set_value
    while another page is current: CHANGED for the Steps page under 20 ms
    after the press (the value function at the next pass, the view hook's
    CHANGED right after it), in the background and on screen, both
    layouts"""
    print("-- Step Seq's pads while another page is current: CHANGED for the Steps page "
          "within 20 ms of the press (background and on screen)")
    project = json.loads((SEQUENCER / "Step_Seq.eproj").read_text(encoding="utf-8"))
    for layout, slot in DETAIL_SLOTS.items():
        lua = project["lua"] + ("\nlocal viewsReady = preset.onReady\nfunction preset.onReady()"
                                "\n    viewsReady()\n    pages.display(%d)\nend\n"
                                % PAGES_CURRENT[layout])
        path = work / ("Step_Seq-pages-%s.eproj" % layout)
        path.write_text(json.dumps(dict(project, lua=lua)), encoding="utf-8")
        an.source_layout(slot, layout)
        an.source_load(slot, path, timeout_ms=60000)
    time.sleep(0.5)
    an.read_view()

    def changed(slot, seconds):
        found = []
        deadline = time.time() + seconds
        while time.time() < deadline:
            found += [e[2] for e in an.read_view()[0]
                      if e[0] == slot and e[1] == z.ANTON_VIEW_CHANGED]
            time.sleep(0.01)
        return found

    for layout, slot in DETAIL_SLOTS.items():
        name = "Step Seq (%s)" % layout
        current = PAGES_CURRENT[layout]
        for where in ("in the background", "on screen"):
            if where == "on screen":
                log.take()
                an.source_foreground(slot, timeout_ms=10000)
                time.sleep(0.4)
                # the first time a slot comes on screen the firmware makes
                # its database file and says it found none to remove
                log.lines += [l for l in an.read_log()[0] if "dangling file" not in l[2]]
            an.read_view()
            idle = changed(slot, 1.0)
            check(an.pages(slot)["current"] == current and not idle,
                  "%s %s: page %d current, idle 1 s: no CHANGED (%s)"
                  % (name, where, current, idle))
            for step, on in ((1, 0), (1, 1)):
                control, value_id = PAGES_ON[layout](step)
                before = pad_colors(an, slot, layout)[step]
                an.read_view()
                started = time.monotonic()
                an.set_value(slot, control, on, value_id)
                got = []
                while (not set(PAGES_CHANGED[layout]) <= set(got)
                       and time.monotonic() - started < 0.5):
                    got += [e[2] for e in an.read_view()[0]
                            if e[0] == slot and e[1] == z.ANTON_VIEW_CHANGED]
                    time.sleep(0.0002)
                took = time.monotonic() - started
                got += changed(slot, 0.3)
                after = pad_colors(an, slot, layout)[step]
                others = sorted(set(got) - {current})
                # the current page's: the Mini's note recoloured there, one (on
                # screen the hook's and the window's 7E 62 may both come)
                mine = got.count(current)
                check(others == PAGES_CHANGED[layout] and took < 0.02
                      and after == (PAD_ON if on else PAD_OFF) and after != before
                      and len(got) <= 2 * len(PAGES_CHANGED[layout]) + 2
                      and (mine == 0 if layout != "mini" else
                           mine == 1 or (mine == 2 and where == "on screen"))
                      and an.pages(slot)["current"] == current,
                      "%s %s: step %d %s by its On (page %d current): CHANGED for pages %s "
                      "after %.1f ms, %d for the current page (%s), pad %d %s -> %s"
                      % (name, where, step + 1, "on" if on else "off", current,
                         PAGES_CHANGED[layout], took * 1000, mine, got, step + 1, before,
                         after))
            # a tap on step 2's pad (the hardware's press and release): the
            # step toggles on the release, by the script's parameterMap.set,
            # whose value function runs at the next pass too: CHANGED for the
            # Steps page within 20 ms of the release (was a map pass, 25 ms)
            pad = PAGES_PAD[layout] + 1
            for _ in range(2):
                before = pad_colors(an, slot, layout)[1]
                an.set_value(slot, pad, 1, "value")
                time.sleep(0.05)
                an.read_view()
                started = time.monotonic()
                an.set_value(slot, pad, 0, "value")
                got = []
                while 1 not in got and time.monotonic() - started < 0.5:
                    got += [e[2] for e in an.read_view()[0]
                            if e[0] == slot and e[1] == z.ANTON_VIEW_CHANGED]
                    time.sleep(0.0002)
                took = time.monotonic() - started
                time.sleep(0.3)
                after = pad_colors(an, slot, layout)[1]
                check(1 in got and took < 0.02 and after != before,
                      "%s %s: a tap on step 2's pad: CHANGED for the Steps page %.1f ms after "
                      "the release, pad %s -> %s" % (name, where, took * 1000, before, after))
            an.read_view()
            idle = changed(slot, 1.0)
            check(not idle, "%s %s: idle again 1 s: no CHANGED (%s)" % (name, where, idle))
        an.source_foreground(-1, timeout_ms=10000)
    for slot in DETAIL_SLOTS.values():
        an.source_unload(slot, timeout_ms=30000)


def test_mini_multi(an, slot, log):
    """the Mini's Multi (context button 1): taps pick steps, Clear turns off
    the picked ones, a hold opens the detail with them, close keeps them"""
    name = "Step Seq (mini)"
    base = PADS["mini"]

    def pad(i):
        return base + i - 1

    on = steps_on(an, slot, "mini")
    push(an, slot, pot=9)  # button 1: Multi on
    multi = [values_of(an, slot, 300 + 4 * k)[0] for k in range(8)] + values_of(an, slot, 332)
    press(an, slot, pad(2))
    press(an, slot, pad(6))
    push(an, slot, pad(9), 1)  # a push on a pad's knob (page 2) picks too
    press(an, slot, pad(6))  # picked again: dropped
    colors = pad_colors(an, slot, "mini")
    want = colors_of(on)
    want[1] = want[8] = PAD_SELECTED
    check(multi == [1] * 9 and steps_on(an, slot, "mini") == on and colors == want
          and marked_steps(an, slot, WIDGET["mini"]) == [2, 9]
          and not overlay_events(an, slot, 0.1),
          "%s: Multi on (button 1; every page's and the detail's Multi: %s): taps pick steps 2, "
          "9 (6 picked and dropped), none toggled, their pads %s" % (name, multi, PAD_SELECTED))
    push(an, slot, pot=10)  # Clear: the picked ones off
    cleared = steps_on(an, slot, "mini")
    want_on = [0 if i in (1, 8) else o for i, o in enumerate(on)]
    check(cleared == want_on and marked_steps(an, slot, WIDGET["mini"]) == [2, 9]
          and pad_colors(an, slot, "mini")[1] == PAD_SELECTED,
          "%s: Clear turns off only steps 2 and 9 (%s), they stay picked" % (name, cleared))
    # a hold opens the detail with the picked steps and the held one
    an.set_value(slot, pad(4), 1)
    time.sleep(0.8)
    an.set_value(slot, pad(4), 0)
    events = overlay_events(an, slot)
    values = detail_controls(an, slot, "mini")
    marked = marked_steps(an, slot, WIDGET["mini"])
    an.set_value(slot, 391, 66)  # Vel on all three
    time.sleep(0.3)
    steps = probe_steps(log)
    check(events == [(9, 1)] and marked == [2, 4, 9] and values[DSTEP][1] == "4 (3 sel)"
          and steps and [steps[i]["velocity"] for i in (1, 3, 8)] == [66, 66, 66]
          and steps[2]["velocity"] != 66,
          "%s: pad 4 held opens the detail with 2, 4 and 9 (%s, %s, Step %r); Vel 66 set on "
          "all three" % (name, events, marked, values[DSTEP][1]))
    an.detail_close(slot)
    events = overlay_events(an, slot)
    check(events == [(9, 0)] and marked_steps(an, slot, WIDGET["mini"]) == [2, 4, 9]
          and pad_colors(an, slot, "mini")[3] == PAD_SELECTED,
          "%s: closed with Multi on: the selection kept" % name)
    push(an, slot, pot=9)  # Multi off: the selection dropped
    after = pad_colors(an, slot, "mini")
    press(an, slot, pad(2))  # a tap toggles again
    check(after == colors_of(want_on) and marked_steps(an, slot, WIDGET["mini"]) == [1]
          and steps_on(an, slot, "mini")[1] == 1,
          "%s: Multi off drops the selection (the pads %s), a tap toggles again" % (name, after))
    for i in (8,):
        press(an, slot, pad(i + 1))  # step 9 on again
    for i in range(16):
        an.set_value(slot, 217 + i, 120 if i % 4 == 0 else 100)
    time.sleep(0.3)


def test_pads_jack(an, slot, pad):
    """steps turned off and on by their pads play no longer, and play"""
    press(an, slot, pad(1))  # step 1 off
    press(an, slot, pad(4))  # step 4 on
    master = jacktest(DETAIL_JACK, "--master", 120, "0.2:locate=0", "0.5:start", seconds=3.0)
    rate, events = jack_events(master)
    seq = note_ons(events, 1)
    _, latency = grid_offsets([f for f, _ in seq], rate, 120, 0.125, 0.25)
    lb = latency / 1000 * 2
    played = set()
    for f, n in seq:
        position = (f / rate * 2 - lb) / 0.25
        k = int(round(position))
        if abs(position - k) <= 0.3:
            played.add(k % 16)
    press(an, slot, pad(1))
    press(an, slot, pad(4))
    check(len(seq) >= 10 and 0 not in played and 3 in played and 11 not in played,
          "Step Seq (JACK): step 1 turned off by its pad plays no longer, step 4 turned on "
          "plays (steps played: %s)" % sorted(played))


# the Automation bank's Mini layouts: slot, file, pages, toggles pushed
# (control, its pot), the scopes
MINI_AUTOMATION = [
    (12, "Basic_LFO", ["LFO", "More"], [(203, 3), (210, 5)], [240]),
    (13, "Dual_LFO", ["LFO 1", "LFO 1 More", "LFO 2", "LFO 2 More"],
     [(203, 3), (210, 5), (223, 3), (230, 5)], [240, 241]),
    (14, "Envelope", ["Envelope", "Notes"], [(211, 3), (208, 5)], [240]),
    (15, "Steps", ["Steps 1-8", "Steps 9-16", "Pattern", "MIDI CC"], [(220, 1)], [240]),
    (16, "Random", ["Random", "More"], [(202, 2), (210, 5)], [240]),
]
STEPS_MINI_JACK = "anton-pt-stepsm"


def test_automation_mini(an, jack, log):
    print("-- the Automation bank's Mini layouts (anton_source_layout \"mini\")")
    expect = {key: lanes for _, key, lanes, _, _ in EXPECT}
    for slot, key, pages, toggles, scopes in MINI_AUTOMATION:
        an.source_layout(slot, "mini")
        an.source_load(slot, PRESETS / (key + ".eproj"),
                       jackname=STEPS_MINI_JACK if jack and key == "Steps" else None,
                       timeout_ms=60000)
        views = check_mini_views(an, slot, key, pages)
        shown = {c["id"]: c for v in views for c in v["controls"]}
        hidden = [c["name"] for c in shown.values() if not c["visible"]]
        check(all(shown.get(s, {}).get("hasPaint") for s in scopes)
              and hidden and set(hidden) == {"CC Out"}
              and all(shown[c]["hasSwitchCallback"] for c, _ in toggles),
              "%s (Mini): its scopes widgets %s, the CC outputs hidden (%d), switch callbacks "
              "on %s" % (key, scopes, len(hidden), [shown[c]["name"] for c, _ in toggles]))
        for name, declared in expect[key].items():
            entry = lane(an, slot, name)
            check(entry is not None and entry["declared"] == declared,
                  "%s (Mini): the lane \"%s\" declared %s, as the mk2's" % (key, name, declared))
    seen = collect(an, 1.5)
    for slot, key, _, _, _ in MINI_AUTOMATION:
        for name, declared in expect[key].items():
            values = seen.get((slot, name), [])
            lo, hi = RANGES[declared]
            inside = all(lo - 1e-6 <= v <= hi + 1e-6 for v in values)
            moving = (max(values) == 0 if name == "Env"
                      else values and max(values) - min(values) > 0.3)
            check(len(values) > 50 and inside and moving,
                  "%s (Mini): \"%s\" runs as the mk2's (%d samples)" % (key, name, len(values)))

    print("-- the Mini's pushes and buttons (Automation)")
    # Basic LFO: Shape and Depth turned on the Mini's ids, the same lane
    an.set_value(12, 201, 4)
    an.set_value(12, 205, 50)
    time.sleep(0.3)
    values = collect(an, 0.6).get((12, "LFO"), [])
    levels = set(round(v, 3) for v in values)
    check(values and levels <= {-0.5, 0.5} and len(levels) == 2,
          "Basic LFO (Mini): Square at Depth 50 (%s)" % sorted(levels)[:6])
    # the toggles: a push turns each on, another off
    states = []
    for slot, key, _, toggles, _ in MINI_AUTOMATION:
        for control, pot in toggles:
            push(an, slot, control, pot)
            on = values_of(an, slot, control)[0]
            push(an, slot, control, pot)
            states.append((key, control, on, values_of(an, slot, control)[0]))
    check(all(on == 1 and off == 0 for _, _, on, off in states),
          "a push on a toggle (Sync, Send CC, Legato) turns it on, another off: %s" % states)
    # Envelope: Trigger pushed (held, let go) and pressed as a pad
    for how in ("pushed", "pressed"):
        if how == "pushed":
            an.switch_control(14, 300, 9, True)
        else:
            an.set_value(14, 304, 1)
        values = collect(an, 0.8).get((14, "Env"), [])
        if how == "pushed":
            an.switch_control(14, 300, 9, False)
        else:
            an.set_value(14, 304, 0)
        values += collect(an, 1.2).get((14, "Env"), [])
        rest = after_sustain(values)
        check(values and max(values) > 0.97 and len(rest) > 20 and rest[-1] == 0,
              "Envelope (Mini): Trigger %s: the lane to the peak (%.3f), the sustain, "
              "released to 0" % (how, max(values) if values else -1))
    # Next and Prev
    turned = [an.pages(15)["current"]]
    push(an, 15, pot=12)
    turned.append(an.pages(15)["current"])
    press(an, 15, 307)
    turned.append(an.pages(15)["current"])
    push(an, 15, 310, 11)
    turned.append(an.pages(15)["current"])
    check(turned == [1, 2, 3, 2], "Steps (Mini): Next, Next pressed, Prev: pages %s" % turned)

    if jack:
        # Steps: Send CC pushed on; a master at 150 BPM: CC 74 a step's value
        push(an, 15, 220, 1)
        master = jacktest(STEPS_MINI_JACK, "--master", 150, "0.3:locate=0", "0.5:start",
                          seconds=3.0)
        rate, events = jack_events(master)
        push(an, 15, 220, 1)
        pattern = [round(v / 100 * 127) for v in STEP_DEFAULTS]
        values = [v for _, v in ccs(events, 74, rolling_only=True)]
        check(len(values) >= 10 and set(values) <= set(pattern),
              "Steps (Mini): Send CC pushed on, CC 74 on its client a step's value at each "
              "change, synced (%d changes)" % len(values))

    for slot, key, _, _, scopes in MINI_AUTOMATION:
        for scope_id in scopes:
            an.widget_watch(slot, scope_id, True)
    time.sleep(1.0)
    for slot, key, _, _, scopes in MINI_AUTOMATION:
        for scope_id in scopes:
            data, generation = an.widget_frame(slot, scope_id)
            ops = anton_widget.decode(data).ops if data else []
            texts = [op.fields.get("text", "") for op in ops if op.name == "text"]
            check(generation > 5 and len(ops) > 10 and texts,
                  "%s (Mini): scope %d recorded again and again (generation %d, %s)"
                  % (key, scope_id, generation, texts[:1]))
            an.widget_watch(slot, scope_id, False)
    stats = an.stats()
    check(stats["widgets"]["impure"]["total"] == 0,
          "paint purity: no impure call (%s)" % stats["widgets"]["impure"]["byApi"])
    errors = [t for level, _, t in log.take() if level == z.ANTON_LOG_ERROR]
    check(not errors, "no error lines in the log: %s" % errors[:3])
    for slot, *_ in MINI_AUTOMATION:
        an.source_unload(slot, timeout_ms=30000)


def grid_offsets(onsets, rate, bpm, step, latency_step=None):
    """the onsets' offsets (ms) from the step grid, the latency (a constant:
    found on the latency_step grid as the one that puts most of them
    nearest, so a ratchet's note between steps does not move it) out; the
    roll's first beat left out (pattern_test.py's grid_spread). The
    latency is known only up to whole latency steps: the smallest that
    fits is taken (pattern_test.py's least_latency)"""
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
    best = least_latency(most)
    o = offsets(best, step)
    middle = sorted(o)[len(o) // 2]
    return max(abs(x - middle) for x in o), best + middle


def least_latency(score):
    """the smallest latency (ms, a quarter-ms step, under 200 ms) whose
    score (the onsets' distance from the grid) is the least: a latency a
    whole grid step more scores the same but for floating-point noise, and
    min() alone took such a one when the noise made it smaller by 1e-13,
    moving every step one back (CI, jackd2 with 1024 frames: Euclid Drums'
    hits on step -1); the latency (two or three JACK periods, 20-64 ms) is
    less than a step at the tempi tested"""
    scores = [(x * 0.25, score(x * 0.25)) for x in range(0, 800)]
    least = min(s for _, s in scores)
    return next(x for x, s in scores if s <= least + 1e-6)


def test_least_latency():
    """notes exactly on the sixteenths at 120 BPM, 13 ms late: the latency
    13 ms, not 138 (one step more, which min() took for its 1e-13 less)"""
    onsets = [i * 6000 + 13 * 48 for i in range(40)]
    _, latency = grid_offsets(onsets, 48000, 120, 0.25)
    check(abs(latency - 13) < 0.01,
          "grid_offsets: the latency the smallest that fits (13 ms: %.2f)" % latency)


def note_ons(events, channel):
    return [(tf, d[1]) for _, tf, d, rolling in events
            if rolling and len(d) == 3 and d[0] == 0x90 + channel - 1 and d[2] > 0]


def test_sequencer_jack(an, seq_slot=SEQ_SLOT, drums_slot=DRUMS_SLOT, transpose=84,
                        layout="mk2"):
    print("-- the Sequencer bank under a JACK timebase master (120 BPM, the %s layout)" % layout)
    rec = jacktest(SEQ_JACK[drums_slot], seconds=5.0)
    master = jacktest(SEQ_JACK[seq_slot], "--master", 120, "--bbt-offset", "0.2:locate=0",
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
    an.set_value(seq_slot, transpose, 12)
    time.sleep(0.2)
    master = jacktest(SEQ_JACK[seq_slot], "--master", 120, "0.2:locate=0", "0.5:start",
                      seconds=2.5)
    _, events = jack_events(master)
    notes = set(n for _, n in note_ons(events, 1))
    check(notes and min(notes) >= min(SEQ_NOTES) + 12,
          "Step Seq transposed +12: the notes an octave up (%s)" % sorted(notes))
    an.set_value(seq_slot, transpose, 0)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lib", default=str(REPO / "build" / "libanton.so"))
    parser.add_argument("--jack", action="store_true")
    args = parser.parse_args()

    test_files()
    test_least_latency()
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
    test_sequencer_mini(an, args.jack, log, work)
    test_automation_mini(an, args.jack, log)
    test_step_details(an, args.jack, log, work)
    test_step_pads(an, args.jack, log, work)
    test_step_pads_pages(an, log, work)
    test_widgets(an, log)
    test_without_engine(an, work, log)
    for slot, *_ in EXPECT:
        an.source_unload(slot, timeout_ms=30000)
    for slot in (SEQ_SLOT, DRUMS_SLOT, MSEQ_SLOT, MDRUMS_SLOT):
        an.source_unload(slot, timeout_ms=30000)
    an.destroy()
    print("%d failure(s)" % len(failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
