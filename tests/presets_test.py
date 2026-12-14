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
    check(result.returncode == 0, "presets/Automation is up to date with tools/presets/ %s"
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
    for key in ("Basic_LFO", "Envelope", "Steps"):
        project = json.loads((PRESETS / (key + ".eproj")).read_text(encoding="utf-8"))
        # false: a global made lazily comes back when it is nil (the script
        # only asks "if not modulation")
        project["lua"] = "modulation = false\n" + project["lua"]
        path = work / (key + "-unit.eproj")
        path.write_text(json.dumps(project), encoding="utf-8")
        an.source_load(10, path, timeout_ms=60000)
        time.sleep(0.2)
        an.request_paint(10, SCOPE)
        time.sleep(0.1)
        data, _ = an.widget_frame(10, SCOPE)
        texts = [op.fields.get("text", "") for op in anton_widget.decode(data).ops
                 if op.name == "text"] if data else []
        check(not an.lanes(10) and any("Needs Anton" in t for t in texts),
              "%s: no lane, its scope says %s" % (key, texts))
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
    test_widgets(an, log)
    test_without_engine(an, work, log)
    for slot, *_ in EXPECT:
        an.source_unload(slot, timeout_ms=30000)
    an.destroy()
    print("%d failure(s)" % len(failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
