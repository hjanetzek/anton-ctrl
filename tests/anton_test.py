#!/usr/bin/env python3
"""anton_test.py - libanton.so through its Python wrapper
(zynlibs/anton/anton.py), as zynthian's engine will use it
(docs/zynthian-inprocess-plan.md, L1 and L2):

- a runtime in a temporary instance directory; the calls' errors (no source,
  a second runtime, the L3 calls);
- an LFO preset (LANE LFO, tests/fixtures/lanelfo; with data/ Send LFO as
  well): its lane read from the lane table, its range, the page
  view (bounds, custom/hasPaint) and the pages; a value set, stepped, reset
  and a knob turned, each read back as a value event; the active value; the
  view events; on the firmware's screen and off it;
- state round trips with it and a step grid preset (STEP GRID,
  tests/fixtures/stepgrid; with data/ Euclidean 1.2 as well): in the same
  runtime (state get, values changed, state set, state get: the same) and
  into a fresh runtime in a child process (one runtime per process);
  Euclidean's own groups (data/ only);
- two sources at once, the LFO in slot 2 and the step grid in slot 5 (each
  on its own JACK client with --jack): page views, pages, knobs, lanes,
  value and view events per slot without crosstalk, the state of one
  restored with the other undisturbed, one unloaded with the other running
  on;
- with --jack, the engine fixture (tests/fixtures/engine) in slots 10-12:
  each source's MIDI out only on its client, a CC into one client reaching
  only its context, two sources following the shared JACK transport
  (build/jacktest as the timebase master), a third loaded while rolling
  joining it at the next bar (Song Position + Continue for it alone, no
  clock before), a master whose tick
  stalls within the beat;
- Lua widgets (L3): the widget fixture (tests/fixtures/widgets) and a step
  grid as two sources: a paint recorded as a display list (header,
  palette indexes, text with the firmware's glyph positions), the op cap's
  bitmap, the visible set (re-recorded on a value change and on repaint(),
  at most at the rate; nothing when not watched), touches and knobs through
  the callbacks (read back from the frame and the value events), errors,
  FRAME_READY with each source's slot, a touch toggling one of the grid's
  steps (STEP mode) and its channel, an unknown op skipped by the decoder,
  the frames gone with the source;
- paint purity (API 5): the suite's paints so far (the LFOs, the step
  grids, the widget fixture) and every widget of every page of a step grid
  painted, touched and turned make no impure call (Euclidean's:
  EUCLIDEAN_IMPURE_CALLS, the survey's finding); the impure fixture (tests/fixtures/widgets/impure.*:
  another control's value set, MIDI sent, the timer's period changed from a
  paint) warned (one ANTON_LOG_WARNING per API with the Lua line, anton_stats
  widgets.impure counted, the calls done), refused and off in child
  runtimes (refused: skipped, the paint still drawn to its end); its pure
  widget (its own repaint included) nothing;
- L4 feedback (API 4): with --jack, two step grid sources at 100 BPM, the
  second restored while the transport rolls (a master 200 frames into the
  bar, and one whose tick stalls): every note of the joined source within
  3 ms of the running source's and on the same pattern step; SysEx for the
  firmware itself (reboot, update mode, Lua, an upload) into a source's Port
  1 in ignored, a log line a second at most, the runtime alive; a dead
  runtime in a child (a reboot let through by ANTON_TEST_SYSEX_THROUGH):
  anton_alive 0, the rings drained then ANTON_EDEAD, the log readable, anton_destroy
  closing both JACK clients. Without JACK: anton_alive; the log levels of a
  step grid's load (no errors, its probes at debug), print() at ANTON_LOG_LUA, a
  Lua error at ANTON_LOG_ERROR;
- groups: with data/, Euclidean's frames in its page views (bounds, cells,
  spans); the groups fixture (tests/fixtures/groups), whose script renames,
  recolours, hides, moves and re-varies its groups from a value function:
  the page view follows and ANTON_VIEW_CONTROLS_CHANGED comes for its slot, in
  the background and on screen;
- no python3 (a child runtime, PATH led by a poisoned python3 that records
  its runs and fails, tools_dir pointing at it): the LFO and step grid
  presets, the engine fixture and the Mini project load and their states
  round-trip in-process
  (host/linux/presetfiles.cpp), no child process made (SIGCHLD counted),
  python3 never run, a broken preset refused with the reason in the log;
- a preset's power commands (commands.run "sleep", "reboot"; child
  runtimes): refused, the runtime alive; allowed by the test-only
  ANTON_TEST_POWER_COMMANDS=1, the reset in the middle of the load
  answers it ANTON_EDEAD at once (tests/fuzz found both);
- the port map (API 10, docs/port-map-plan.md): the port map fixture
  (tests/fixtures/portmap): the default from its device's port, a map's
  routes (chain, port, null dropped and counted), the USB HOST ports, the
  JACK ports' names and order, labels cut to 10 characters, overlays in the
  unit's vocabulary relabelled (and one not), midi.portName/portRoute, a
  doubled map refused, bad maps, the map across a state restore and a
  reload; with data/, Acid Machine's default and PORT list, Key Zones' zone
  on USB DEV 1 reaching midi_out with "merge" (--jack);
- the Mini (API 11, docs/mini-plan.md): the Mini fixture project
  (tests/fixtures/mini): anton_pages' device, the page view's 4 x 2 grid,
  cells and spans (a control over two columns and both rows), its context
  buttons ("buttons", a control's "button", row 3), the Mini's pots in
  "inputs" and "knobs", page 2's cells; knob pushes (anton_switch_pot) to
  setSwitchCallback in the background and on screen (the event's type, id
  and valueId), a turn on a context button doing nothing, a lower-row knob
  turning its control; anton_source_layout's refusals; with data/, HARP's
  two layouts chosen (mk2 6 x 6, mini 4 x 2) and its keyboard's knob
  switch (a push on knob 3: the Config page);
- switch callbacks by control and script page switches (API 12, the
  pageswitch fixture, tests/fixtures/pageswitch): anton_switch_control
  reaches a page-2 control while page 1 is current (anton_switch_pot the
  current page's), its refusals; ANTON_VIEW_PAGE_SWITCHED for each way a
  script switches pages (pages.display, commands.run switchPage,
  switchPageNext, switchPagePrev, from a timer), exactly one with the slot
  and page within 200 ms, in the background and on screen, the current
  page view then on it; none for a page view of another page, a display of
  the current page, a control-set switch or a switch undone at once; none
  lost across the moves on and off the screen;
- view events for every page (API next, an inline preset): a script
  recolouring (or re-varying) a control of page 3 while page 1 is current
  gives ANTON_VIEW_CHANGED for page 3 alone, once, within 300 ms, in the
  background and on screen; the current page's recolour exactly its
  CHANGED; none while idle; a reload of the same preset CONTROLS_CHANGED
  and no CHANGED;
- detail pages and the long press (API next, S1b-1, tests/fixtures/detail):
  "detail" in the page lists; ANTON_TOUCH_LONG to a touch callback that
  opens the detail page (DOWN, LONG, UP; a tap's CLICK toggles instead);
  the page view's "overlay", ANTON_VIEW_OVERLAY once per open and close,
  the detail page's view and its knobs, anton_turn_pot on its controls while
  it shows and on the page's after; closed by anton_detail_close (EREFUSED
  when none), pages.closeDetail, the panel's Close pad, a page switch (the
  close before PAGE_SWITCHED), a reload, a state restore, an unload;
  pages.onDetailChange; refusals; in the background and on screen, kept
  across moves off the screen and back;
- the log ring drained; nothing on stdout or stderr from the library (the
  child process's output is checked); unload; destroy.

    tests/anton_test.py [--lib build/libanton.so] [--jack]
    tests/anton_test.py --lib build-asan/libanton.so
    tests/anton_test.py --lib build-tsan/libanton.so

A sanitizer build of the library needs its runtime loaded first: the test
runs itself again with LD_PRELOAD set (the library's NEEDED libasan or
libtsan, from gcc -print-file-name). The community presets come from data/
(or $ANTON_DATA); our fixtures stand in for them (see "Which preset a check
runs on" below), so without data/ only the parts about those presets
themselves are skipped (SKIP lines). --jack: also JACK clients for the
sources (needs a JACK server).
"""
import argparse
import json
import math
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import anton as z  # noqa: E402
import anton_widget as zw  # noqa: E402

DATA = Path(os.environ.get("ANTON_DATA", REPO / "data"))
SEND_LFO = DATA / "Send LFO.eproj"
EUCLIDEAN = DATA / "Euclidean 1.2.eproj"

# Which preset a check runs on. data/ (the community presets) is never
# published, so CI has none; our own fixtures (tools/make_ci_fixtures.py)
# stand in for them: LANE LFO (tests/fixtures/lanelfo: a Lua LFO on a lane,
# two pages, persisted data) for Send LFO, STEP GRID (tests/fixtures/stepgrid:
# a Lua widget step grid played on the transport, four pages, a persisted
# pattern bank) for Euclidean 1.2.
#   - A check of Anton's own code (lanes, page views, values, state round
#     trips, two sources, widgets and touches, paint purity, the join, the
#     load block, log levels, no python3, the quiet child) runs on our
#     fixture always, and on the community preset as well when data/ has it,
#     so a local run keeps exercising the real presets.
#   - Where the second preset is incidental (the watchdog's other source), it
#     is our fixture alone.
#   - What is about a community preset itself stays data/-only: Euclidean's
#     own groups (its Modulation and Config frames), its impure-call count as
#     the survey found it (EUCLIDEAN_IMPURE_CALLS), HARP's two layouts, Acid
#     Machine's and Key Zones' port maps.
LANELFO = HERE / "fixtures" / "lanelfo" / "lanelfo.epr"
STEPGRID = HERE / "fixtures" / "stepgrid" / "stepgrid.epr"
# an LFO preset: its file, its name, a stem for the work files
LANE_LFO_PRESET = {"path": LANELFO, "name": "LANE LFO", "stem": "lanelfo"}
SEND_LFO_PRESET = {"path": SEND_LFO, "name": "Send LFO", "stem": "sendlfo"}
# a step grid preset: its file, name and stem; its first page; a modulation
# card (a widget filling its own background with black: id, name); its clock
# source control and the value for MIDI clock; channel 1's pulses control;
# how many widgets it has at least; whether its own groups are checked
STEP_GRID_PRESET = {"path": STEPGRID, "name": "STEP GRID", "stem": "stepgrid",
                    "page": "Patterns", "card": (71, "CH1 MOD"), "clock": (3, 1),
                    "pulses": 11, "widgets": 12, "groups": False}
EUCLIDEAN_PRESET = {"path": EUCLIDEAN, "name": "Euclidean 1.2", "stem": "euclidean",
                    "page": "Patterns", "card": (136, "CH1 MOD"), "clock": (2, 1),
                    "pulses": 15, "widgets": 20, "groups": True}


def have_community():
    """data/ has Send LFO and Euclidean 1.2"""
    return SEND_LFO.exists() and EUCLIDEAN.exists()


def lfo_presets():
    """LANE LFO, and Send LFO with data/"""
    return [LANE_LFO_PRESET] + ([SEND_LFO_PRESET] if have_community() else [])


def grid_presets():
    """STEP GRID, and Euclidean 1.2 with data/"""
    return [STEP_GRID_PRESET] + ([EUCLIDEAN_PRESET] if have_community() else [])

failures = []
SLOW = 1


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


def expect_error(code, call, *args, **kwargs):
    try:
        call(*args, **kwargs)
    except z.AntonError as error:
        return error.code == code, "%s" % error
    return False, "no error"


def needed_sanitizer(lib):
    """The sanitizer runtime the library needs (libasan.so..., libtsan.so...), or None."""
    try:
        out = subprocess.run(["readelf", "-d", str(lib)], capture_output=True, text=True).stdout
    except OSError:
        return None
    for line in out.splitlines():
        if "NEEDED" in line and ("libasan" in line or "libtsan" in line):
            return line.split("[")[1].split("]")[0]
    return None


def preload_sanitizer(lib):
    """Runs the test again with the sanitizer's runtime preloaded, if the library needs one."""
    name = needed_sanitizer(lib)
    if not name or name in os.environ.get("LD_PRELOAD", ""):
        return
    path = subprocess.run(["gcc", "-print-file-name=" + name], capture_output=True,
                          text=True).stdout.strip()
    env = dict(os.environ)
    env["LD_PRELOAD"] = path
    # Python itself leaks at exit and is not instrumented
    env.setdefault("ASAN_OPTIONS", "detect_leaks=0:abort_on_error=1")
    env.setdefault("UBSAN_OPTIONS", "print_stacktrace=1:halt_on_error=1")
    supp = HERE / "anton-tsan.supp"
    env.setdefault("TSAN_OPTIONS", "halt_on_error=1:second_deadlock_stack=1:suppressions=%s" % supp)
    print("(running again with LD_PRELOAD=%s)" % path, flush=True)
    os.execve(sys.executable, [sys.executable] + sys.argv, env)


def watchdog_ms():
    """The Lua watchdog's limit for the suite's runtime: the library's
    default, 250 ms, times the sanitizer's slowdown (a wall-clock budget)"""
    return 250 * SLOW


def wait_for(predicate, seconds):
    deadline = time.time() + seconds * SLOW
    while time.time() < deadline:
        result = predicate()
        if result:
            return result
        time.sleep(0.02)
    return predicate()


def collect_values(an, seconds, until=None):
    events = []
    deadline = time.time() + seconds * SLOW
    while time.time() < deadline:
        got, _ = an.read_values()
        events += got
        if until and any(until(e) for e in events):
            break
        time.sleep(0.02)
    return events


def jack_ports(pattern):
    """The JACK ports whose names match pattern (a regular expression), in
    the server's order: (outputs, inputs); None without libjack or a
    server."""
    import ctypes
    import ctypes.util
    try:
        jack = ctypes.CDLL(ctypes.util.find_library("jack") or "libjack.so.0")
    except OSError:
        return None
    jack.jack_client_open.restype = ctypes.c_void_p
    jack.jack_client_open.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.c_void_p]
    jack.jack_get_ports.restype = ctypes.POINTER(ctypes.c_char_p)
    jack.jack_get_ports.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
                                    ctypes.c_ulong]
    jack.jack_free.argtypes = [ctypes.c_void_p]
    jack.jack_client_close.argtypes = [ctypes.c_void_p]
    client = jack.jack_client_open(b"anton-test-lsp", 1, None)  # JackNoStartServer
    if not client:
        return None
    result = []
    for flags in (2, 1):  # JackPortIsOutput, JackPortIsInput
        names = jack.jack_get_ports(client, pattern.encode(), b"midi", flags)
        listed = []
        if names:
            i = 0
            while names[i]:
                listed.append(names[i].decode())
                i += 1
            jack.jack_free(names)
        result.append(listed)
    jack.jack_client_close(client)
    return tuple(result)


def preset_entries(state):
    return {p["slot"]: p for p in state["presets"]}


def same_state(a, b, label, keys=("name", "foreground", "epr", "lua", "data", "performance",
                                  "values")):
    pa, pb = preset_entries(a), preset_entries(b)
    check(sorted(pa) == sorted(pb), "%s: the same slots %s / %s" % (label, sorted(pa), sorted(pb)))
    for slot in pa:
        if slot in pb:
            differ = [k for k in keys if pa[slot].get(k) != pb[slot].get(k)]
            check(not differ, "%s: slot %d the same (%s)" % (label, slot, ", ".join(differ) or
                                                            "all of " + ", ".join(keys)))


def child(lib, mode, args, env=None):
    """Runs "--child MODE ARGS" in a fresh process (a fresh runtime): its
    stdout and stderr, and its exit status."""
    process = subprocess.run([sys.executable, str(Path(__file__)), "--lib", str(lib), "--child",
                              mode] + [str(a) for a in args],
                             capture_output=True, text=True, timeout=300,
                             env=dict(os.environ, **(env or {})))
    return process.returncode, process.stdout, process.stderr


def run_child(lib, mode, args):
    """The child's side: prints nothing; its result in a file."""
    an = z.anton(str(lib))
    work = Path(args[0])
    result = {}
    if mode == "restore":
        state, again = args[1], args[2]
        an.create(str(work / "instance"), transport=z.ANTON_TRANSPORT_INTERNAL, timeout_ms=120000)
        an.state_set(0, state, timeout_ms=120000)
        time.sleep(0.5)
        an.state_get(0, again, timeout_ms=60000)
        result["lanes"] = an.lanes(0, timeout_ms=10000)
        result["log"] = [line for line in an.read_log()[0]]
        an.destroy()
    elif mode == "quiet":
        # the library's whole life, for the check that it writes nothing to
        # stdout or stderr
        an.create(str(work / ("instance-quiet-%s" % Path(args[1]).stem)),
                  transport=z.ANTON_TRANSPORT_INTERNAL,
                  timeout_ms=120000)
        # a fresh card: its creation logs no errors (no setup file is routine)
        result["createErrors"] = [line[2] for line in an.read_log()[0]
                                  if line[0] == z.ANTON_LOG_ERROR]
        an.source_load(0, args[1], timeout_ms=120000)
        time.sleep(1)
        an.page_view(0, timeout_ms=10000)
        an.set_value(0, 1, 10, "value", timeout_ms=10000)
        an.turn_pot(0, 1, 3, timeout_ms=10000)
        an.state_get(0, str(work / "quiet.json"), timeout_ms=60000)
        an.source_unload(0, timeout_ms=60000)
        result["log"] = len(an.read_log()[0])
        an.destroy()
    elif mode == "dead":
        # a runtime the firmware stops (a reboot SysEx let through to its API
        # by the test-only ANTON_TEST_SYSEX_THROUGH=1): the rings drain,
        # then ANTON_EDEAD; the log still reads; anton_destroy closes the clients
        an.create(str(work / "instance"), transport=z.ANTON_TRANSPORT_JACK, timeout_ms=120000)
        an.source_load(0, args[1], jackname="an-dead", timeout_ms=120000)
        an.source_load(1, args[1], jackname="an-dead2", timeout_ms=120000)
        result["aliveBefore"] = an.alive()
        result["portsBefore"] = jack_ports("^an-dead")
        sender = JackTest("an-dead", "0.3:sysex=F00021457F78F7", seconds=1.5)
        sender.result()
        deadline = time.time() + 20 * SLOW
        while an.alive() and time.time() < deadline:
            time.sleep(0.02)
        result["aliveAfter"] = an.alive()
        result["aliveCall"] = an.libanton.anton_alive(an.rt)
        for name, read in (("values", an.read_values), ("view", an.read_view),
                           ("lanes", an.read_lanes)):
            drained, code = 0, None
            for _ in range(10000):
                try:
                    drained += len(read()[0])
                except z.AntonError as error:
                    code = error.code
                    break
            result[name] = [drained, code]
        log = []
        for _ in range(20):
            log += [list(line) for line in an.read_log()[0]]
        result["log"] = log
        try:
            an.stats()
            result["stats"] = "answered"
        except z.AntonError as error:
            result["stats"] = error.code
        try:
            an.set_value(0, 3, 50)
            result["call"] = "answered"
        except z.AntonError as error:
            result["call"] = error.code
        t = time.time()
        an.destroy()
        result["destroySeconds"] = time.time() - t
        result["portsAfter"] = jack_ports("^an-dead")
    elif mode == "nopython":
        # no python3 (PATH starts with a poisoned one that records its runs
        # and fails) and an ignored tools_dir: the presets load and their
        # states round-trip in-process, and no child process is made (a
        # SIGCHLD would count it)
        import signal
        jack = args[1] == "1"
        children = []
        signal.signal(signal.SIGCHLD, lambda number, frame: children.append(number))
        an.create(str(work / "instance"), transport=z.ANTON_TRANSPORT_JACK if jack
                  else z.ANTON_TRANSPORT_INTERNAL, tools_dir=str(work / "poison"), timeout_ms=120000)
        result["states"] = {}
        result["seconds"] = {}
        for slot, (name, preset) in enumerate(json.loads(args[2])):
            t = time.time()
            an.source_load(slot, preset, jackname=("an-nopy-%d" % slot) if jack else None,
                           timeout_ms=120000)
            loaded = time.time() - t
            time.sleep(0.3)
            first, second = work / ("%s-1.json" % slot), work / ("%s-2.json" % slot)
            an.state_get(slot, str(first), timeout_ms=60000)
            t = time.time()
            an.state_set(slot, str(first), timeout_ms=120000)
            restored = time.time() - t
            an.state_get(slot, str(second), timeout_ms=60000)
            result["states"][name] = [json.loads(first.read_text()), json.loads(second.read_text())]
            result["seconds"][name] = [loaded, restored]
        try:
            an.source_load(9, str(work / "not-a-preset.epr"), timeout_ms=60000)
            result["refused"] = None
        except z.AntonError as error:
            result["refused"] = str(error)
        result["children"] = len(children)
        result["log"] = [line[2] for line in an.read_log()[0]]
        an.destroy()
    elif mode == "purity":
        # the impure fixture under another anton_options.paint_purity
        purity = int(args[1])
        an.create(str(work / ("instance-purity-%d" % purity)),
                  transport=z.ANTON_TRANSPORT_INTERNAL, timeout_ms=120000, paint_purity=purity)
        an.source_load(0, args[2], timeout_ms=120000)
        time.sleep(0.3)
        an.read_log()
        an.read_values()
        for _ in range(2):
            an.request_paint(0, 1, timeout_ms=10000)
        an.request_paint(0, 3, timeout_ms=10000)
        time.sleep(0.5)
        result["texts"] = texts_of(frame_of(an, 0, 1)[0])
        result["pureTexts"] = texts_of(frame_of(an, 0, 3)[0])
        result["groups"] = [g["name"] for g in an.page_view(0)["groups"]]
        result["values"] = [list(e[:6]) for e in an.read_values()[0]]
        result["log"] = [list(line) for line in an.read_log()[0]]
        result["impure"] = an.stats()["widgets"]["impure"]
        an.destroy()
        mode = "purity-%d" % purity
    elif mode == "noexit":
        # a process that ends without anton_destroy, with a modulation and
        # its lane running: the runtime is destroyed at exit, before the
        # library's static objects (they were destroyed under the running
        # firmware thread: a use-after-free under ASan)
        an.create(str(work / "instance-noexit"), transport=z.ANTON_TRANSPORT_INTERNAL,
                  lane_rate=1000, timeout_ms=120000)
        an.source_load(0, str(HERE / "fixtures" / "modulation" / "englfo.epr"),
                       timeout_ms=60000)
        time.sleep(0.5)
        result["lanes"] = len(an.read_lanes()[0])
        (work / ("child-%s.json" % mode)).write_text(json.dumps(result))
        # a normal exit: Python finalises, then the C atexit handlers run
        sys.exit(0)
    elif mode == "power":
        # a preset whose main chunk runs commands.run("reboot") (a power
        # command): refused in the library; with the test-only
        # ANTON_TEST_POWER_COMMANDS=1 the reset happens in the middle
        # of the load, which must answer ANTON_EDEAD at once (the command the
        # firmware thread had in hand), not time out
        an.create(str(work / "instance-power"), transport=z.ANTON_TRANSPORT_INTERNAL,
                  timeout_ms=120000)
        epr = work / "power.epr"
        epr.write_text('{"version":2,"name":"POWER","pages":[{"id":1,"name":"P"}],'
                       '"devices":[],"controls":[]}')
        (work / "power.lua").write_text('commands.run("sleep")\ncommands.run("reboot")\n'
                                        'print("power: still here")\n')
        started = time.time()
        try:
            an.source_load(0, str(epr), timeout_ms=60000)
            result["load"] = 0
        except z.AntonError as error:
            result["load"] = error.code
        result["seconds"] = time.time() - started
        result["alive"] = an.alive()
        log = []
        for _ in range(20):
            log += [list(line) for line in an.read_log()[0]]
        result["log"] = log
        if result["alive"]:
            an.destroy()
        mode = "power-%s" % args[1]
    (work / ("child-%s.json" % mode)).write_text(json.dumps(result))
    return 0


def test_errors(an):
    print("-- errors")
    ok, text = expect_error(z.ANTON_ENOSOURCE, an.page_view, 0)
    check(ok, "a page view without a source: ENOSOURCE (%s)" % text)
    ok, text = expect_error(z.ANTON_EINVAL, an.page_view, 99)
    check(ok, "slot 99: EINVAL (%s)" % text)
    for name, call in (("anton_request_paint", lambda: an.request_paint(0, 1)),
                       ("anton_widget_watch", lambda: an.widget_watch(0, 1)),
                       ("anton_touch_control", lambda: an.touch_control(0, 1, z.ANTON_TOUCH_DOWN, 0, 0)),
                       ("anton_pot_control", lambda: an.pot_control(0, 1, 1, z.ANTON_POT_CHANGE, 1))):
        ok, text = expect_error(z.ANTON_ENOSOURCE, call)
        check(ok, "%s without a source: ENOSOURCE (%s)" % (name, text))
    check(an.widget_frame(0, 1) == (b"", 0), "anton_widget_frame before any frame: nothing, "
          "generation 0")
    options = z.anton_options()
    an.libanton.anton_options_init(options)
    options.dir = b"/nonexistent-but-refused-first"
    check(not an.libanton.anton_create(options) and "one runtime per process" in an.last_error(),
          "a second runtime: refused (%s)" % an.last_error())
    ok, text = expect_error(z.ANTON_EIO, an.source_load, 0, "/nonexistent.epr")
    check(ok, "a missing preset: EIO (%s)" % text)
    check(an.alive() and an.libanton.anton_alive(an.rt) == 1, "anton_alive: 1")
    check(an.libanton.anton_alive(None) == z.ANTON_EINVAL, "anton_alive(NULL): EINVAL")


def test_send_lfo(an, work, lib, jack, lfo):
    name = lfo["name"]
    print("-- %s (%s)" % (name, lfo["path"].name))
    jackname = "anton-test" if jack else None
    t = time.time()
    an.source_load(0, lfo["path"], jackname=jackname, timeout_ms=60000 * SLOW)
    check(True, "loaded in %.2f s" % (time.time() - t))

    # lanes: the table's latest sample, its sequence number growing
    lanes = wait_for(lambda: an.read_lanes()[0], 3)
    check(lanes and lanes[0][0] == 0 and lanes[0][1] == "output",
          "a lane: slot 0, \"output\": %s" % lanes)
    samples = []
    seqs = []
    deadline = time.time() + 3.0
    while time.time() < deadline:
        got, overflow = an.read_lanes()
        for slot, lane, value, seq in got:
            if lane == "output":
                samples.append(value)
                seqs.append(seq)
        time.sleep(0.01)
    check(len(samples) >= 50, "lane samples read at 100 Hz for 3 s: %d" % len(samples))
    check(all(b > a for a, b in zip(seqs, seqs[1:])), "their sequence numbers grow")
    check(samples and all(-1.0 <= v <= 1.0 for v in samples) and max(samples) - min(samples) > 1.0,
          "the samples are in -1..1 and swing (%.3f .. %.3f)" % (
              min(samples) if samples else 0, max(samples) if samples else 0))
    listing = an.lanes(0)
    check(len(listing) == 1 and listing[0]["name"] == "output" and listing[0]["range"] == "-1..1"
          and listing[0]["samples"] > 50, "anton_lanes: output, range -1..1: %s" % listing)

    # the page view and the pages
    view = an.page_view(0)
    check(view["page"] == {"id": 1, "name": "LFO"}, "page view: page 1 LFO: %s" % view["page"])
    controls = view["controls"]
    check(controls and all(isinstance(c["bounds"], list) and len(c["bounds"]) == 4
                           and all(isinstance(n, int) for n in c["bounds"]) for c in controls),
          "every control has bounds [x, y, w, h] (%d controls)" % len(controls))
    check(all(c.get("custom") is (c["type"] == "custom") and isinstance(c.get("hasPaint"), bool)
              and c.get("hasPotCallback") is False and c.get("hasTouchCallback") is False
              for c in controls),
          "every control has custom, hasPaint, hasPotCallback and hasTouchCallback")
    check(len(view["knobs"]) == 12, "12 knobs")
    pages = an.pages(0)
    check(pages["current"] == 1 and [p["name"] for p in pages["pages"]] == ["LFO", "Config"],
          "pages: %s" % pages)
    other = an.page_view(0, 2)
    check(other["page"]["id"] == 2 and all(k["controlId"] is None for k in other["knobs"]),
          "page 2's view: %s, no knobs" % other["page"])
    ok, text = expect_error(z.ANTON_EREFUSED, an.page_view, 0, 9)
    check(ok, "page 9: EREFUSED (%s)" % text)

    # input, and the value events
    rate = next(c for c in controls if c["id"] == 1)
    value = rate["values"][0]
    target = (value["min"] + value["max"]) // 2 + 3
    an.read_values()
    an.set_value(0, 1, target, "value")
    events = collect_values(an, 2, lambda e: e[1] == 1 and e[3] == target)
    match = [e for e in events if e[1] == 1 and e[3] == target]
    check(match and match[-1][0] == 0 and match[-1][2] == "value"
          and match[-1][5] == z.ANTON_ORIGIN_INTERNAL and match[-1][6] != "",
          "set_value 1 = %d: the value event came back: %s" % (target, match[-1:]))
    view = an.page_view(0)
    now = next(c for c in view["controls"] if c["id"] == 1)["values"][0]["value"]
    check(now == target, "the page view shows it: %s" % now)
    an.step_value(0, 1, 2, "value")
    events = collect_values(an, 2, lambda e: e[1] == 1 and e[3] == target + 2)
    check(any(e[1] == 1 and e[3] == target + 2 for e in events), "step_value +2: %d" % (target + 2))
    an.reset_value(0, 1, "value")
    events = collect_values(an, 2, lambda e: e[1] == 1 and e[3] == value["default"])
    check(any(e[1] == 1 and e[3] == value["default"] for e in events),
          "reset_value: the default %s" % value["default"])
    an.turn_pot(0, 1, 5, z.ANTON_POT_WITH_TOUCH)
    events = collect_values(an, 2, lambda e: e[1] == 1)
    check(any(e[1] == 1 and e[5] == z.ANTON_ORIGIN_INTERNAL for e in events),
          "turn_pot 1 by 5: a value event of control 1: %s" % events[-1:])
    an.touch_pot(0, 1, True)
    an.touch_pot(0, 1, False)
    an.set_active_value(0, 1, "value")
    ok, text = expect_error(z.ANTON_EREFUSED, an.set_active_value, 0, 1, "nope")
    check(ok, "set_active_value of a value it has not: EREFUSED (%s)" % text)
    ok, text = expect_error(z.ANTON_EREFUSED, an.set_value, 0, 999, 1, "value")
    check(ok, "set_value of control 999: EREFUSED (%s)" % text)
    check(an.libanton.anton_set_value(an.rt, 0, 1, b"value", float(target), 0) == 0,
          "timeout 0: queued, not waited for")
    collect_values(an, 0.5)

    # view events: the load's "controls changed" came (a source in the
    # background: the screen is on an empty slot)
    view_events, overflow = an.read_view()
    kinds = {e[1] for e in view_events if e[0] == 0}
    check(z.ANTON_VIEW_CONTROLS_CHANGED in kinds and not overflow,
          "view events: controls changed (%s)" % sorted(kinds))

    stats = an.stats()
    sources = [{k: v for k, v in source.items() if k in ("slot", "jackname", "loaded",
                                                          "foreground")}
               for source in stats["sources"]]
    check(stats["firmware"]["passes"] > 0 and sources == [
        {"slot": 0, "jackname": jackname or "", "loaded": True, "foreground": False}]
          and stats["rings"]["lanes"]["count"] == 1 and stats["firmware"]["shownSlot"] != 0,
          "stats: one source in the background, the screen elsewhere: %s"
          % json.dumps(stats)[:300])
    if jack:
        client = stats["sources"][0].get("jack", {})
        check(stats["jack"]["running"] and stats["jack"]["clients"] == 1
              and client.get("running") and client.get("client") == jackname,
              "the JACK client %s runs: %s" % (jackname, client))

    # on screen: the window's page view and its view events, then back
    an.read_view()
    an.source_foreground(0, timeout_ms=10000 * SLOW)
    check(an.stats()["sources"][0]["foreground"], "anton_source_foreground: on screen")
    view = an.page_view(0)
    check(view["page"]["id"] == 1 and len(view["knobs"]) == 12
          and any(k["controlId"] == 1 for k in view["knobs"]),
          "its page view on screen, the knobs named: %s" % view["knobs"][:2])
    an.set_value(0, 1, target, "value")
    collect_values(an, 0.3)
    view_events = wait_for(lambda: [e for e in an.read_view()[0]
                                    if e[0] == 0 and e[1] == z.ANTON_VIEW_CHANGED], 2)
    check(view_events, "view changed (7E 62) on screen: %s" % view_events[:3])
    an.source_foreground(-1, timeout_ms=10000 * SLOW)
    check(not an.stats()["sources"][0]["foreground"], "anton_source_foreground(-1): off screen")
    if jack:
        ports = jack_ports("^%s:" % jackname)
        check(ports is not None and ports[0][:1] == ["%s:midi_out" % jackname]
              and ports[1][:1] == ["%s:Port 1 in" % jackname] and len(ports[0]) == 8
              and len(ports[1]) == 5,
              "its ports, midi_out and Port 1 in first: %s" % (ports,))

    # state: a round trip in this runtime, and into a fresh one
    an.set_value(0, 1, target, "value")
    an.turn_pot(0, 2, -9)
    time.sleep(0.3)
    stem = lfo["stem"]
    saved_path = work / ("%s.json" % stem)
    an.state_get(0, saved_path)
    saved = json.loads(saved_path.read_text())
    check(saved["format"] == "electra-state" and [p["slot"] for p in saved["presets"]] == [1]
          and saved["presets"][0]["name"] == name, "state_get: %s in slot 1" % name)
    an.set_value(0, 1, target - 7, "value")
    an.turn_pot(0, 2, 15)
    time.sleep(0.3)
    t = time.time()
    an.state_set(0, saved_path, timeout_ms=60000 * SLOW)
    check(True, "state_set in %.2f s" % (time.time() - t))
    an.state_get(0, work / ("%s-again.json" % stem))
    same_state(saved, json.loads((work / ("%s-again.json" % stem)).read_text()),
               "%s round trip (same runtime)" % name)
    now = next(c for c in an.page_view(0)["controls"] if c["id"] == 1)["values"][0]["value"]
    check(now == target, "the restored value shows: %s" % now)
    status, out, err = child(lib, "restore", [work, saved_path, work / ("%s-child.json" % stem)])
    check(status == 0, "the fresh runtime restored it (exit %d) %s" % (status, err[-2000:]))
    if status == 0:
        same_state(saved, json.loads((work / ("%s-child.json" % stem)).read_text()),
                   "%s round trip (fresh runtime)" % name)
        lanes = json.loads((work / "child-restore.json").read_text())["lanes"]
        check([l["name"] for l in lanes] == ["output"], "its lane: %s" % lanes)


def test_euclidean(an, work, lib, grid, lfo):
    name = grid["name"]
    print("-- %s (%s)" % (name, grid["path"].name))
    t = time.time()
    an.source_load(0, grid["path"], timeout_ms=60000 * SLOW)
    check(True, "loaded in place of %s in %.2f s" % (lfo["name"], time.time() - t))
    pages = an.pages(0)
    check(len(pages["pages"]) >= 1, "pages: %s" % [p["name"] for p in pages["pages"]])
    view = an.page_view(0)
    painted = [c["id"] for c in view["controls"] if c["hasPaint"]]
    check(painted and all(c["custom"] for c in view["controls"] if c["hasPaint"]),
          "Custom controls with a paint callback (the step grids): %s" % painted)
    check(view["page"]["id"] == 1 and view["groups"] == [],
          "page view groups: none on Patterns (%s)" % view["groups"])
    if grid["groups"]:
        euclidean_groups(an)
    for pot, steps in ((1, 12), (2, -20), (3, 30), (7, 15)):
        an.turn_pot(0, pot, steps)
    time.sleep(0.5)
    # Euclidean writes its pattern state (its Lua data) when it ends: a load
    # in its place ends it (the new one recalls it), so the state has it
    # (a restore no longer does: the state's files replace what the old
    # preset wrote at its end; tests/engine_test.py calls
    # persistPatternState() over the control port for the same reason).
    # STEP GRID persists its bank at its first load.
    an.source_load(0, grid["path"], timeout_ms=60000 * SLOW)
    time.sleep(0.5)
    stem = grid["stem"]
    saved_path = work / ("%s.json" % stem)
    an.state_get(0, saved_path, timeout_ms=30000 * SLOW)
    saved = json.loads(saved_path.read_text())
    check(saved["presets"][0]["name"] == name and saved["presets"][0]["lua"]
          and saved["presets"][0]["data"],
          "state_get: %s with its script and data (%d bytes)" % (name, len(saved_path.read_text())))
    for pot, steps in ((1, -5), (3, -10)):
        an.turn_pot(0, pot, steps)
    time.sleep(0.3)
    an.state_set(0, saved_path, timeout_ms=60000 * SLOW)
    an.state_get(0, work / ("%s-again.json" % stem), timeout_ms=30000 * SLOW)
    same_state(saved, json.loads((work / ("%s-again.json" % stem)).read_text()),
               "%s round trip (same runtime)" % name)
    status, out, err = child(lib, "restore", [work, saved_path, work / ("%s-child.json" % stem)])
    check(status == 0, "the fresh runtime restored it (exit %d) %s" % (status, err[-2000:]))
    if status == 0:
        same_state(saved, json.loads((work / ("%s-child.json" % stem)).read_text()),
                   "%s round trip (fresh runtime)" % name)


def euclidean_groups(an):
    """Euclidean's own groups: the Modulation page's frames, cells and spans
    as the controls' (a frame is in the row of the controls it holds, a
    label bar in the row it heads); the Patterns page has none"""
    mod = an.page_view(0, 6)
    groups = {g["id"]: g for g in mod["groups"]}
    dest = groups.get(621, {})
    check(mod["page"]["name"] == "Modulation"
          and dest == {"id": 621, "name": "MODULATION DEST / DEPTH", "color": "FFFFFF",
                       "variant": "default", "visible": True, "bounds": [14, 96, 659, 81],
                       "cell": {"row": 2, "column": 1}, "span": {"columns": 4, "rows": 1}},
          "page view groups: Modulation's MODULATION DEST / DEPTH frame: %s" % dest)
    check(groups.get(20, {}).get("cell") == {"row": 1, "column": 5}
          and groups.get(20, {}).get("span") == {"columns": 2, "rows": 1}
          and groups.get(20, {}).get("bounds") == [682, 6, 325, 16],
          "page view groups: MOD SOURCE LOCATION, a label bar over row 1, columns 5-6: %s"
          % groups.get(20))
    check(len(groups) == 5 and [g["id"] for g in mod["groups"]] == sorted(groups)
          and all(0 <= g["bounds"][0] and g["bounds"][0] + g["bounds"][2] <= 1024
                  and 0 <= g["bounds"][1] and g["bounds"][1] + g["bounds"][3] <= 600
                  and 1 <= g["cell"]["row"] <= 6 and 1 <= g["cell"]["column"] <= 6
                  and g["cell"]["column"] + g["span"]["columns"] <= 7
                  and g["cell"]["row"] + g["span"]["rows"] <= 7 and g["visible"]
                  for g in mod["groups"]),
          "page view groups: Modulation's five, in id order, on the screen and the grid: %s"
          % [(g["name"], g["cell"], g["span"]) for g in mod["groups"]])
    config = an.page_view(0, 2)["groups"]
    check(any(g["name"] == "PATTERN CONTROLS" and g["span"] == {"columns": 2, "rows": 2}
              for g in config),
          "page view groups: Config's PATTERN CONTROLS spans two rows: %s"
          % [(g["name"], g["span"]) for g in config])


# --- L2: several sources in one runtime ---

FIXTURE = HERE / "fixtures" / "engine" / "source.epr"
WIDGETS = HERE / "fixtures" / "widgets" / "widgets.epr"
IMPURE = HERE / "fixtures" / "widgets" / "impure.epr"
# the paint purity survey's finding (docs/zynthian-inprocess-plan.md 14):
# Euclidean's paint callbacks make no call with a side effect
EUCLIDEAN_IMPURE_CALLS = 0
JACKTEST = REPO / "build" / "jacktest"


def build_jacktest():
    source = HERE / "tools" / "jacktest.c"
    if JACKTEST.exists() and JACKTEST.stat().st_mtime >= source.stat().st_mtime:
        return True
    JACKTEST.parent.mkdir(parents=True, exist_ok=True)
    return subprocess.run(["cc", "-O2", "-o", str(JACKTEST), str(source), "-ljack", "-lm"],
                          stderr=subprocess.DEVNULL).returncode == 0


class JackTest:
    """build/jacktest (tests/tools/jacktest.c) against a client: reads its
    midi_out, writes into its Port 1 in, runs a script; optionally the
    timebase master."""

    def __init__(self, target, *args, seconds=6.0):
        self.target = target
        self.process = subprocess.Popen(
            [str(JACKTEST), target, "--seconds", str(seconds * SLOW), "--wait", "20"]
            + [str(a) for a in args], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)

    def result(self):
        """(rate, events [(seconds, rolling, bytes)], acts {name: seconds}, stderr)"""
        out, err = self.process.communicate(timeout=120 * SLOW)
        rate = 48000
        events, acts = [], {}
        self.transport_events = []  # (transport frame, bytes)
        self.sizes = []  # (size, sum of the bytes) of the events over 8 bytes
        for line in out.splitlines():
            parts = line.split()
            if parts[:1] == ["rate"]:
                rate = int(parts[1])
            elif parts[:1] == ["ev"]:
                events.append((int(parts[1]), parts[3] == "1", bytes(int(b, 16) for b in parts[4:])))
                self.transport_events.append((int(parts[2]), events[-1][2]))
            elif parts[:1] == ["act"]:
                acts[parts[2]] = int(parts[1])
            elif parts[:1] == ["sx"]:
                self.sizes.append((int(parts[2]), int(parts[3])))
        self.rate = rate
        events = [(frame / rate, rolling, data) for frame, rolling, data in events]
        acts = {name: frame / rate for name, frame in acts.items()}
        return rate, events, acts, err


def notes_on(events):
    """[(seconds, note)] of the note-ons"""
    return [(t, d[1]) for t, _, d in events if len(d) == 3 and d[0] & 0xF0 == 0x90 and d[2] > 0]


def test_two_sources(an, work, jack, lfo_preset, grid):
    lfo_name, grid_name = lfo_preset["name"], grid["name"]
    print("-- two sources: %s in slot 2, %s in slot 5" % (lfo_name, grid_name))
    lfo, euclid = 2, 5
    names = {lfo: "an-lfo", euclid: "an-euclid"} if jack else {lfo: None, euclid: None}
    an.read_view()
    an.read_values()
    an.source_load(lfo, lfo_preset["path"], jackname=names[lfo], timeout_ms=60000 * SLOW)
    an.source_load(euclid, grid["path"], jackname=names[euclid], timeout_ms=60000 * SLOW)
    stats = an.stats()
    check([(s["slot"], s["loaded"], s["foreground"]) for s in stats["sources"]]
          == [(lfo, True, False), (euclid, True, False)],
          "both loaded, both pinned in the background: %s" % stats["sources"])
    if jack:
        check(stats["jack"]["clients"] == 2
              and [s["jack"]["client"] for s in stats["sources"]] == [names[lfo], names[euclid]],
              "each on its own JACK client: %s" % [s.get("jack") for s in stats["sources"]])
        for slot in (lfo, euclid):
            ports = jack_ports("^%s:" % names[slot])
            check(ports is not None and ports[0][:1] == ["%s:midi_out" % names[slot]]
                  and ports[1][:1] == ["%s:Port 1 in" % names[slot]] and len(ports[0]) == 8
                  and len(ports[1]) == 5, "%s's ports, M3's order" % names[slot])

    # page views and pages per slot
    a, b = an.page_view(lfo), an.page_view(euclid)
    check(a["page"]["name"] == "LFO" and b["page"]["name"] == grid["page"],
          "page views per slot: %s / %s" % (a["page"], b["page"]))
    check([p["name"] for p in an.pages(lfo)["pages"]] == ["LFO", "Config"]
          and grid["page"] in [p["name"] for p in an.pages(euclid)["pages"]],
          "anton_pages per slot")
    check(any(k["controlId"] for k in a["knobs"]) and any(k["controlId"] for k in b["knobs"]),
          "the knobs of a source in the background: %s" % a["knobs"][:2])

    # view events per slot: each load's "controls changed"
    view_events = []
    deadline = time.time() + 1.0 * SLOW
    while time.time() < deadline:
        view_events += an.read_view()[0]
        time.sleep(0.05)
    changed = {e[0] for e in view_events if e[1] == z.ANTON_VIEW_CONTROLS_CHANGED}
    check({lfo, euclid} <= changed, "controls changed for both slots: %s" % sorted(changed))

    # lanes: the LFO's, slot 2
    lanes = wait_for(lambda: [l for l in an.read_lanes()[0] if l[1] == "output"], 3)
    check(lanes and all(l[0] == lfo for l in lanes), "%s's lane is slot %d's: %s"
          % (lfo_name, lfo, lanes[:1]))
    listing = an.lanes(lfo)
    check([l["name"] for l in listing] == ["output"] and an.lanes(euclid) == [],
          "anton_lanes per slot: %s" % listing)

    # value events per slot, no crosstalk
    rate = next(c for c in a["controls"] if c["id"] == 1)["values"][0]
    target = (rate["min"] + rate["max"]) // 2 + 5
    an.read_values()
    an.set_value(lfo, 1, target, "value")
    events = collect_values(an, 2, lambda e: e[0] == lfo and e[1] == 1 and e[3] == target)
    check(any(e[0] == lfo and e[1] == 1 and e[3] == target for e in events)
          and not any(e[0] == euclid for e in events),
          "set_value on slot %d: its value event, none of slot %d: %s"
          % (lfo, euclid, events[-3:]))
    an.read_values()
    an.turn_pot(euclid, 1, 3)
    events = collect_values(an, 2, lambda e: e[0] == euclid)
    check(events and all(e[0] == euclid for e in events),
          "turn_pot on slot %d: only its events: %s" % (euclid, events[-3:]))
    check(next(c for c in an.page_view(lfo)["controls"] if c["id"] == 1)["values"][0]["value"]
          == target, "slot %d's value stays" % lfo)

    # the state of one, the other undisturbed
    saved = work / "two-lfo.json"
    an.state_get(lfo, saved)
    state = json.loads(saved.read_text())
    check([p["slot"] for p in state["presets"]] == [lfo + 1]
          and state["presets"][0]["name"] == lfo_name and state["presets"][0]["pinned"],
          "state_get(%d): %s alone, pinned" % (lfo, lfo_name))
    an.state_get(euclid, work / "two-euclid.json")
    check([p["name"] for p in json.loads((work / "two-euclid.json").read_text())["presets"]]
          == [grid_name], "state_get(%d): %s alone" % (euclid, grid_name))
    an.set_value(lfo, 1, target - 9, "value")
    euclid_view = an.page_view(euclid)
    euclid_control = next(c for c in euclid_view["controls"]
                          if c["values"] and c["values"][0]["max"] > c["values"][0]["min"] + 4
                          and c["visible"])
    ev = euclid_control["values"][0]
    euclid_value = ev["min"] + 2 if ev["value"] != ev["min"] + 2 else ev["min"] + 3
    an.set_value(euclid, euclid_control["id"], euclid_value, ev["id"])
    time.sleep(0.3)
    an.read_view()
    t = time.time()
    an.state_set(lfo, saved, timeout_ms=60000 * SLOW)
    check(True, "state_set(%d) in %.2f s" % (lfo, time.time() - t))
    now = next(c for c in an.page_view(lfo)["controls"] if c["id"] == 1)["values"][0]["value"]
    check(now == target, "slot %d restored: %s" % (lfo, now))
    other = next(c for c in an.page_view(euclid)["controls"]
                 if c["id"] == euclid_control["id"])["values"][0]["value"]
    check(other == euclid_value, "slot %d undisturbed by the restore: %s (set %s)"
          % (euclid, other, euclid_value))
    stats = an.stats()
    check([(s["slot"], s["loaded"]) for s in stats["sources"]] == [(lfo, True), (euclid, True)]
          and (not jack or stats["jack"]["clients"] == 2),
          "both still loaded (and on their clients)")
    contexts = json.loads((work / "two-lfo.json").read_text())
    an.state_get(lfo, work / "two-lfo-again.json")
    same_state(contexts, json.loads((work / "two-lfo-again.json").read_text()),
               "slot %d round trip beside another source" % lfo)

    # unloading one leaves the other running
    an.source_unload(lfo, timeout_ms=30000 * SLOW)
    ok, text = expect_error(z.ANTON_ENOSOURCE, an.page_view, lfo)
    check(ok, "slot %d unloaded: ENOSOURCE" % lfo)
    check(an.page_view(euclid)["page"]["name"] == grid["page"], "slot %d runs on" % euclid)
    an.read_values()
    an.turn_pot(euclid, 2, -2)
    check(collect_values(an, 2, lambda e: e[0] == euclid), "slot %d still answers" % euclid)
    check([s["slot"] for s in an.stats()["sources"]] == [euclid], "one source left")
    if jack:
        check(jack_ports("^%s:" % names[lfo]) == ([], []), "slot %d's client gone" % lfo)
        check(jack_ports("^%s:" % names[euclid])[0][:1] == ["%s:midi_out" % names[euclid]],
              "slot %d's client stays" % euclid)
    an.source_unload(euclid, timeout_ms=30000 * SLOW)
    check(an.stats()["sources"] == [], "none left")


GROUPS = HERE / "fixtures" / "groups" / "groups.epr"
MINI = HERE / "fixtures" / "mini" / "mini-test.eproj"
HARP = DATA / "HARP 2.4.eproj"
WATCHDOG = HERE / "fixtures" / "watchdog" / "watchdog.epr"


def view_events_of(an, slot, kind, seconds):
    """The view events of slot of that kind within seconds (stops at the first)."""
    found = []

    def poll():
        events, _ = an.read_view()
        found.extend(e for e in events if e[0] == slot and e[1] == kind)
        return found
    wait_for(poll, seconds)
    return found


VIEWPAGES_LUA = """
-- anton_test.py (test_view_pages): STEP (control 1, page 1) recolours a
-- control of page 3 (1, 3), of page 1 (2), sets page 3's variant (4)
function onStep(valueObject, value)
    if value == 1 then
        controls.get(3):setColor(0xFF0000)
    elseif value == 2 then
        controls.get(2):setColor(0x00FF00)
    elseif value == 3 then
        controls.get(3):setColor(0x0000FF)
    elseif value == 4 then
        controls.get(3):setVariant(2)
    end
end
"""


def viewpages_epr():
    def control(cid, name, page, pot, function=None):
        value = {"id": "value", "min": 0, "max": 10, "defaultValue": 0,
                 "message": {"deviceId": 1, "type": "virtual", "parameterNumber": cid,
                             "min": 0, "max": 10}}
        if function:
            value["function"] = function
        return {"id": cid, "type": "fader", "name": name, "color": "F49500", "pageId": page,
                "controlSetId": 1, "bounds": [20 + 167 * (pot - 1), 28, 146, 56],
                "inputs": [{"potId": pot, "valueId": "value"}], "values": [value]}
    return json.dumps({"version": 2, "name": "VIEW PAGES",
                       "pages": [{"id": 1, "name": "ONE"}, {"id": 2, "name": "TWO"},
                                 {"id": 3, "name": "THREE"}],
                       "devices": [{"id": 1, "name": "D", "port": 1, "channel": 1}],
                       "controls": [control(1, "STEP", 1, 1, "onStep"),
                                    control(2, "HERE", 1, 2), control(3, "FAR", 3, 1)]})


def test_view_pages(an, work):
    """ANTON_VIEW_CHANGED for a view change on any page (API next): a
    script recolouring a control of page 3 while page 1 is current gives
    CHANGED for page 3 (polled, at most 100 ms), in the background and on
    screen; the current page's recolour exactly its CHANGED; none when
    idle."""
    print("-- view events for every page (a script recolours page 3 while page 1 is current)")
    epr = work / "viewpages.epr"
    epr.write_text(viewpages_epr())
    lua = work / "viewpages.lua"
    lua.write_text(VIEWPAGES_LUA)
    slot = 44
    an.source_load(slot, str(epr), str(lua), timeout_ms=60000 * SLOW)
    check(an.pages(slot)["current"] == 1, "loaded on page 1")
    time.sleep(0.4)

    def changed(seconds):
        found = []
        deadline = time.time() + seconds * SLOW
        while time.time() < deadline:
            found += [e[2] for e in an.read_view()[0]
                      if e[0] == slot and e[1] == z.ANTON_VIEW_CHANGED]
            time.sleep(0.01)
        return found

    def color(page, control):
        return next(c["color"] for c in an.page_view(slot, page)["controls"]
                    if c["id"] == control)

    for where in ("in the background", "on screen"):
        if where == "on screen":
            an.source_foreground(slot, timeout_ms=10000 * SLOW)
            time.sleep(0.4)
        an.set_value(slot, 1, 0, "value")
        time.sleep(0.3)
        an.read_view()
        idle = changed(1.0)
        check(not idle, "%s: idle 1 s, no CHANGED: %s" % (where, idle))
        for value, page, control, want in ((1, 3, 3, "FF0000"), (3, 3, 3, "0000FF")):
            an.read_view()
            started = time.time()
            an.set_value(slot, 1, value, "value")
            got = []
            wait_for(lambda: got.extend(changed(0.02)) or 3 in got, 0.3 * SLOW)
            took = time.time() - started
            got += changed(0.3)
            # on screen the window's CHANGED for page 1 may come too (STEP's
            # value changed there)
            others = [p for p in got if p != 1 or where != "on screen"]
            check(others == [page] and color(page, control) == want
                  and an.pages(slot)["current"] == 1,
                  "%s: page 3's control recoloured (%s) while page 1 is current: CHANGED for "
                  "page 3 alone, once, after %.0f ms: %s" % (where, want, took * 1000, got))
        an.read_view()
        an.set_value(slot, 1, 4, "value")
        got = changed(0.5)
        others = [p for p in got if p != 1 or where != "on screen"]
        check(others == [3], "%s: page 3's control's variant: CHANGED for page 3: %s"
              % (where, got))
        an.read_view()
        an.set_value(slot, 1, 2, "value")
        got = changed(0.5)
        check(got and set(got) == {1} and (len(got) == 1 or where == "on screen")
              and len(got) <= 2 and color(1, 2) == "00FF00",
              "%s: the current page's control recoloured: its CHANGED (page 1) alone: %s"
              % (where, got))
        an.read_view()
        idle = changed(1.0)
        check(not idle, "%s: idle again 1 s, no CHANGED: %s" % (where, idle))
        # back for the next round: the file's colours (a load gives no CHANGED)
        an.source_load(slot, str(epr), str(lua), timeout_ms=60000 * SLOW)
        time.sleep(0.4)
        got = [e for e in an.read_view()[0] if e[0] == slot]
        check(z.ANTON_VIEW_CONTROLS_CHANGED in [e[1] for e in got]
              and z.ANTON_VIEW_CHANGED not in [e[1] for e in got] or where == "on screen",
              "%s: a reload: CONTROLS_CHANGED, no CHANGED: %s" % (where, got))
    an.source_foreground(-1, timeout_ms=10000 * SLOW)
    an.source_unload(slot, timeout_ms=30000 * SLOW)
    an.read_view()


VIEWPUSH_LUA = """
-- anton_test.py (test_view_push): STEP (control 1, page 1) recolours FAR
-- (control 3, page 3: 1, 3), HERE (control 2, page 1: 2), each stamped on
-- the data pipe "stamp" (CLOCK_MONOTONIC, the moment of the setColor) just
-- before; 6/7 switch page 1's control set (no setter: the poll's alone);
-- 5 floods: FAR recoloured every millisecond for 1 s (schedule.every),
-- then its last colour, 0xFFFF00, stamped with 99
local stamp = nil
local flood = nil
local function mark(value)
    if not stamp then
        stamp = pipe.acquire("stamp")
    end
    pipe.send(stamp, value)
end
function onStep(valueObject, value)
    if value == 1 then
        mark(value)
        controls.get(3):setColor(0xFF0000)
    elseif value == 2 then
        mark(value)
        controls.get(2):setColor(0x00FF00)
    elseif value == 3 then
        mark(value)
        controls.get(3):setColor(0x0000FF)
    elseif value == 4 then
        mark(value)
        controls.get(2):setColor(0xF49500)
    elseif value == 6 then
        pages.setActiveControlSet(2)
    elseif value == 7 then
        pages.setActiveControlSet(1)
    elseif value == 5 and not flood then
        local started = schedule.now()
        local n = 0
        mark(50)
        flood = schedule.every(1, function()
            n = n + 1
            if schedule.now() - started >= 1000 then
                schedule.cancel(flood)
                flood = nil
                mark(99)
                controls.get(3):setColor(0xFFFF00)
                print("flood " .. n)
            else
                controls.get(3):setColor(n % 2 == 0 and 0x00FFFF or 0xFF00FF)
            end
        end)
    end
end
"""


def test_view_push(an, work):
    """Push-based view events (API next): a setter's change (a script's
    recolour of page 3 while page 1 is current) reaches the host as
    ANTON_VIEW_CHANGED a few ms after the script's call (the library's next
    pass plus view_coalesce_ms, not the poll's 100 ms), in the background
    and on screen; a change without a hook (a control-set switch) still by
    the ten-a-second poll; none when idle; a flood (a script recolouring
    every millisecond for 1 s) at most one CHANGED per page per 5 ms, the
    last state reported. The script stamps each change on a data pipe
    (CLOCK_MONOTONIC), so the latency is from its call, not from the
    host's set_value (whose value function waits for the map pass)."""
    print("-- push-based view events (a setter's change within a few ms)")
    epr = work / "viewpush.epr"
    epr.write_text(viewpages_epr())
    lua = work / "viewpush.lua"
    lua.write_text(VIEWPUSH_LUA)
    slot = 45
    an.source_load(slot, str(epr), str(lua), timeout_ms=60000 * SLOW)
    time.sleep(0.4)
    check(an.stats()["rings"]["view"]["coalesceMs"] == 5, "view_coalesce_ms: 5 (the default)")
    an.read_lane_samples()

    def drain():
        return [e for e in an.read_view()[0] if e[0] == slot]

    def stamps():
        return [(s.value, s.time_us / 1e6) for s in an.read_lane_samples()[0]
                if s.slot == slot and s.name == "stamp"]

    def latency(value, page):
        """ms from the script's stamp to the CHANGED for page seen (the
        reader spinning)"""
        drain()
        stamps()
        an.set_value(slot, 1, value, "value")
        started = time.monotonic()
        seen = None
        while time.monotonic() - started < 0.5 * SLOW:
            if any(e[1] == z.ANTON_VIEW_CHANGED and e[2] == page for e in drain()):
                seen = time.monotonic()
                break
            time.sleep(0.0002)
        marks = [t for v, t in stamps() if v == value]
        return (seen - marks[0]) * 1000 if seen and marks else None

    for where in ("in the background", "on screen"):
        if where == "on screen":
            an.source_foreground(slot, timeout_ms=10000 * SLOW)
            time.sleep(0.4)
        an.set_value(slot, 1, 0, "value")
        time.sleep(0.3)
        drain()
        time.sleep(1.0)
        idle = [e for e in drain() if e[1] == z.ANTON_VIEW_CHANGED]
        check(not idle, "%s: idle 1 s, no CHANGED: %s" % (where, idle))
        took = []
        for value in (1, 3, 1, 3, 1, 3):
            took.append(latency(value, 3))
            time.sleep(0.03 + 0.01 * len(took))
        check(all(ms is not None and ms < 15 * SLOW for ms in took),
              "%s: page 3 recoloured while page 1 is current: CHANGED for page 3 within 15 ms "
              "of the script's call: %s ms" % (where, [ms and round(ms, 1) for ms in took]))
        time.sleep(0.3)
        took = []
        for value in (2, 4):
            took.append(latency(value, 1))
            time.sleep(0.05)
        check(all(ms is not None and ms < 15 * SLOW for ms in took),
              "%s: the current page's control recoloured: its CHANGED within 15 ms: %s ms"
              % (where, [ms and round(ms, 1) for ms in took]))
        time.sleep(0.3)
        late = [e for e in drain() if e[1] == z.ANTON_VIEW_CHANGED and e[2] != 1]
        check(not late, "%s: no other page's CHANGED after them: %s" % (where, late))
        an.set_value(slot, 1, 0, "value")

    an.source_foreground(-1, timeout_ms=10000 * SLOW)
    time.sleep(0.4)
    print("-- a change without a hook (a control-set switch): the poll's")
    for value in (6, 7):
        drain()
        hooked = an.stats()["rings"]["view"]["hookEvents"]
        an.set_value(slot, 1, value, "value")
        started = time.monotonic()
        seen = wait_for(lambda: any(e[1] == z.ANTON_VIEW_CHANGED and e[2] == 1
                                    for e in drain()), 0.5)
        ms = (time.monotonic() - started) * 1000
        check(seen and ms < 150 * SLOW and an.stats()["rings"]["view"]["hookEvents"] == hooked,
              "pages.setActiveControlSet(%d) in the background: CHANGED for page 1 from the "
              "poll within 150 ms of the call: %.0f ms (hook events %d -> %d)"
              % (value - 5, ms, hooked, an.stats()["rings"]["view"]["hookEvents"]))

    for where in ("in the background", "on screen"):
        print("-- a flood %s: a script recolouring page 3 every ms for 1 s" % where)
        if where == "on screen":
            an.source_foreground(slot, timeout_ms=10000 * SLOW)
        an.set_value(slot, 1, 0, "value")
        time.sleep(0.4)
        drain()
        stamps()
        an.read_log()
        an.set_value(slot, 1, 5, "value")
        events = []
        marks = []
        deadline = time.monotonic() + 1.5 * SLOW
        while time.monotonic() < deadline and not any(v == 99 for v, _ in marks):
            events += [(time.monotonic(), e) for e in drain()]
            marks += stamps()
            time.sleep(0.001)
        settle = time.monotonic() + 0.03 * SLOW
        while time.monotonic() < settle:
            events += [(time.monotonic(), e) for e in drain()]
            time.sleep(0.0002)
        marks += stamps()
        lines = lua_lines(an, "flood ", 1)
        began = [t for v, t in marks if v == 50]
        ended = [t for v, t in marks if v == 99]
        flood = [t for t, e in events if e[1] == z.ANTON_VIEW_CHANGED and e[2] == 3]
        other = [e for t, e in events if e[1] != z.ANTON_VIEW_CHANGED or e[2] not in (1, 3)]
        colour = next(c["color"] for c in an.page_view(slot, 3)["controls"] if c["id"] == 3)
        runs = int(lines[0].split("flood ")[1]) if lines else 0
        span = (ended[0] - began[0]) if began and ended else 1
        check(runs > 300 and began and ended
              and 50 < len(flood) <= 2 + 200 * span,
              "%s: %d recolours in %.2f s: %d CHANGED for page 3 (%.0f/s, at most 200/s)"
              % (where, runs, span, len(flood), len(flood) / span))
        check(not other, "%s: the flood: no other event: %s" % (where, other[:5]))
        check(flood and ended and flood[-1] >= ended[0] and colour == "FFFF00",
              "%s: the flood's last state reported: a CHANGED %s the last recolour, page 3 "
              "shows it (%s)" % (where, "%.1f ms after" % ((flood[-1] - ended[0]) * 1000)
                                 if flood and ended else "none after", colour))
        time.sleep(0.3 * SLOW)
        after = [e for e in drain() if e[1] == z.ANTON_VIEW_CHANGED and e[2] == 3]
        check(not after, "%s: after the flood: no CHANGED from the poll (the hook reported "
              "the last state): %s" % (where, after))
    an.source_foreground(-1, timeout_ms=10000 * SLOW)
    an.source_unload(slot, timeout_ms=30000 * SLOW)
    an.read_view()


def test_empty_inputs(an, work):
    """A control with "inputs": [] has no knob, and the parser doesn't read a
    bogus input from the ']' (it logged "deserializeJson() failed: NoMemory")."""
    print("-- a control with an empty inputs list")
    epr = work / "empty-inputs.epr"
    epr.write_text('{"version":2,"name":"EMPTY INPUTS","pages":[{"id":1,"name":"P"}],'
                   '"devices":[{"id":1,"name":"D","port":1,"channel":1}],'
                   '"controls":[{"id":1,"type":"fader","name":"NO KNOB","pageId":1,'
                   '"controlSetId":1,"bounds":[20,28,146,56],"inputs":[  ],'
                   '"values":[{"id":"value","min":0,"max":127,"message":{"deviceId":1,'
                   '"type":"cc7","parameterNumber":1,"min":0,"max":127}}]},'
                   '{"id":2,"type":"fader","name":"KNOB","pageId":1,"controlSetId":1,'
                   '"bounds":[187,28,146,56],"inputs":[{"potId":2,"valueId":"value"}],'
                   '"values":[{"id":"value","min":0,"max":127,"message":{"deviceId":1,'
                   '"type":"cc7","parameterNumber":2,"min":0,"max":127}}]}]}')
    an.read_log()
    slot = 43
    an.source_load(slot, str(epr), timeout_ms=60000 * SLOW)
    log = [t for _, _, t in an.read_log()[0]]
    view = an.page_view(slot)
    controls = {c["id"]: c for c in view["controls"]}
    check(not any("NoMemory" in t or "deserializeJson" in t for t in log)
          and controls[1]["inputs"] == [] and controls[2]["inputs"]
          and controls[2]["inputs"][0]["potId"] == 2,
          "\"inputs\": [] gives no input and no parse error: %s / %s"
          % (controls[1]["inputs"], [t for t in log if "deserialize" in t][:2]))
    an.source_unload(slot, timeout_ms=30000 * SLOW)


def test_lua_watchdog(an, work):
    """The Lua watchdog (API 7, on by default at 250 ms): a preset's endless
    loop is cut short with a Lua error, logged as a warning naming the slot
    and the function, counted in anton_stats; that source and the others go on.
    A short busy loop is not cut."""
    print("-- the Lua watchdog (tests/fixtures/watchdog)")
    slot, other = 41, 42
    an.source_load(slot, WATCHDOG, timeout_ms=60000 * SLOW)
    an.source_load(other, LANELFO, timeout_ms=60000 * SLOW)
    check(an.stats()["luaWatchdog"]["limitMs"] == watchdog_ms(),
          "on: %d ms (250 ms, the default, times the sanitizer's slowdown)" % watchdog_ms())
    an.read_log()
    an.set_value(slot, 1, 2, "value")
    time.sleep(0.5)
    log = an.read_log()[0]
    check(any("BUSY" in t for _, _, t in log)
          and not any("lua watchdog" in t for _, _, t in log),
          "a short busy loop runs to its end, not cut")
    an.read_lanes()
    t = time.time()
    an.set_value(slot, 1, 1, "value")
    log = []

    def cut_logged():
        log.extend(an.read_log()[0])
        return any("lua watchdog" in text for _, _, text in log)
    wait_for(cut_logged, 1.5)
    time.sleep(0.2 * SLOW)
    log.extend(an.read_log()[0])
    cut = [(level, text) for level, _, text in log if "lua watchdog" in text]
    check(cut and all(level == z.ANTON_LOG_WARNING for level, _ in cut)
          and ("slot %d" % slot) in cut[0][1] and "onLoop" in cut[0][1],
          "the endless loop cut short, a warning naming slot and function: %s" % cut[:2])
    stats = an.stats()["luaWatchdog"]
    mine = [e for e in stats["bySlot"] if e["slot"] == slot]
    check(stats["cuts"] >= 1 and mine and "onLoop" in mine[0]["where"],
          "counted in anton_stats: %s" % stats)
    check(an.alive() == 1, "the runtime is alive")
    view = an.page_view(slot, timeout_ms=10000)
    check(view and view.get("controls"), "the looping source answers its page view")
    lanes = [l for l in an.read_lanes()[0] if l[0] == other]
    check(lanes, "the other source's lane kept running (%d samples)" % len(lanes))
    an.source_unload(slot, timeout_ms=30000 * SLOW)
    an.source_unload(other, timeout_ms=30000 * SLOW)


def lua_lines(an, needle, seconds=2):
    """the Lua lines of the log ring that contain needle, waiting up to
    seconds for one"""
    found = []

    def poll():
        found.extend(line[2] for line in an.read_log()[0] if needle in line[2])
        return bool(found)
    wait_for(poll, seconds)
    return found


def test_mini(an, work):
    """A Mini preset: the page view in the Mini's grid, its pots, its
    context buttons; knob pushes; the layout chosen per slot."""
    print("-- the Mini (tests/fixtures/mini)")
    slot = 44
    ok, text = expect_error(z.ANTON_EINVAL, an.source_layout, slot, "keyboard")
    check(ok, "anton_source_layout: another name refused (%s)" % text)
    ok, text = expect_error(z.ANTON_EINVAL, an.source_layout, 72, "mini")
    check(ok, "anton_source_layout: slot 72 refused (%s)" % text)
    an.source_layout(slot, None)
    an.source_layout(slot, "auto")
    an.read_log()
    an.source_load(slot, MINI, timeout_ms=60000 * SLOW)
    pages = an.pages(slot)
    check(pages.get("device") == "mini" and [p["name"] for p in pages["pages"]] == ["MAIN", "SECOND"],
          "anton_pages: device mini, its pages: %s" % pages)
    view = an.page_view(slot)
    controls = {c["id"]: c for c in view["controls"]}
    check(view.get("grid") == {"columns": 4, "rows": 2, "device": "mini"},
          "the grid: %s" % view.get("grid"))
    cells = {c["id"]: (c["cell"]["row"], c["cell"]["column"], c["span"]["columns"],
                       c["span"]["rows"], [i["potId"] for i in c["inputs"]], c["button"])
             for c in view["controls"]}
    check(cells == {1: (1, 1, 1, 1, [1], 0), 2: (1, 2, 1, 1, [2], 0), 3: (1, 3, 2, 2, [3, 8], 0),
                    5: (2, 1, 1, 1, [5], 0), 6: (2, 2, 1, 1, [6], 0), 9: (3, 1, 1, 1, [9], 1),
                    10: (3, 2, 1, 1, [10], 2), 11: (3, 3, 1, 1, [11], 3),
                    12: (3, 4, 1, 1, [12], 4)},
          "cells, spans, pots and buttons in the Mini's grid: %s" % cells)
    check(view.get("buttons") == [{"slot": n, "controlId": c, "potId": 8 + n}
                                  for n, c in ((1, 9), (2, 10), (3, 11), (4, 12))],
          "buttons: %s" % view.get("buttons"))
    check([(k["potId"], k["controlId"]) for k in view["knobs"]]
          == [(1, 1), (2, 2), (3, 3), (4, None), (5, 5), (6, 6), (7, None), (8, 3), (9, 9),
              (10, 10), (11, 11), (12, 12)], "knobs, the Mini's pots: %s" % view["knobs"])
    check(controls[3]["hasSwitchCallback"] and controls[11]["hasSwitchCallback"]
          and not controls[1]["hasSwitchCallback"], "hasSwitchCallback: SCOPE and MODE")
    groups = {g["name"]: (g["cell"]["row"], g["cell"]["column"], g["span"]["columns"])
              for g in view["groups"]}
    check(groups == {"OSC": (1, 1, 2), "FILTER": (1, 3, 2), "TRANSPORT": (3, 1, 4)},
          "groups in the Mini's grid: %s" % groups)
    second = an.page_view(slot, 2)
    cells2 = {c["id"]: (c["cell"]["row"], c["cell"]["column"]) for c in second["controls"]}
    check(cells2 == {21: (1, 1), 22: (2, 4)} and all(b["controlId"] is None
                                                     for b in second["buttons"]),
          "page 2: its cells, no buttons: %s" % cells2)

    # knob pushes, in the background
    an.read_log()
    an.switch_pot(slot, 3, True)
    an.switch_pot(slot, 3, False)
    an.switch_pot(slot, 11, True)
    lines = lua_lines(an, "mini switch", 2)
    time.sleep(0.3)
    lines += [line[2] for line in an.read_log()[0] if "mini switch" in line[2]]
    check([l.split("mini switch ")[1] for l in lines]
          == ["3 type 1 id 2 value a", "3 type 3 id 2 value a", "11 type 1 id 10 value value"],
          "pushes on knob 3 and context button 3 (background): %s" % lines)
    ok, text = expect_error(z.ANTON_EINVAL, an.switch_pot, slot, 13, True)
    check(ok, "anton_switch_pot: pot 13 refused (%s)" % text)
    an.switch_pot(slot, 1, True)  # no switch callback: nothing, no error
    # by control (API 12): a context button's pot and SCOPE's second input
    an.read_log()
    an.switch_control(slot, 11, 11, True)
    an.switch_control(slot, 11, 11, False)
    an.switch_control(slot, 3, 8, True)
    lines = lua_lines(an, "mini switch", 2)
    time.sleep(0.3)
    lines += [line[2] for line in an.read_log()[0] if "mini switch" in line[2]]
    check([l.split("mini switch ")[1] for l in lines]
          == ["11 type 1 id 10 value value", "11 type 3 id 10 value value", "3 type 1 id 7 value b"],
          "anton_switch_control: MODE's context button 3 (pot 11), SCOPE's pot 8: %s" % lines)
    ok, text = expect_error(z.ANTON_EINVAL, an.switch_control, slot, 11, 3, True)
    check(ok, "anton_switch_control: pot 3 is not MODE's (%s)" % text)
    # a context button is a switch only; the lower row's knob 5 turns WAVE
    an.read_values()
    an.turn_pot(slot, 9, 16, z.ANTON_POT_KNOB_STEPS)
    an.turn_pot(slot, 5, 16, z.ANTON_POT_KNOB_STEPS)
    values = collect_values(an, 1)
    changed = {v[1] for v in values if v[0] == slot}
    check(5 in changed and 9 not in changed, "turns: WAVE on pot 5, nothing on pot 9 (%s)"
          % sorted(changed))
    # on screen
    an.source_foreground(slot, timeout_ms=10000 * SLOW)
    time.sleep(0.3)
    an.read_log()
    an.switch_pot(slot, 8, True)
    lines = lua_lines(an, "mini switch", 2)
    check(lines and lines[0].endswith("mini switch 3 type 1 id 7 value b"),
          "a push on knob 8 (on screen): SCOPE's b: %s" % lines)
    on_screen = an.page_view(slot)
    check(on_screen["grid"]["device"] == "mini" and [k["controlId"] for k in on_screen["knobs"]][:9]
          == [1, 2, 3, None, 5, 6, None, 3, 9], "on screen: the same knobs: %s"
          % on_screen["knobs"][:9])
    an.source_foreground(-1, timeout_ms=10000 * SLOW)
    an.source_unload(slot, timeout_ms=30000 * SLOW)

    if not HARP.exists():
        print("SKIP HARP's two layouts: no %s" % HARP)
        return
    print("-- HARP's two layouts (data/)")
    slot = 46
    an.source_layout(slot, "mk2")
    an.source_load(slot, HARP, timeout_ms=60000 * SLOW)
    check(an.pages(slot)["device"] == "mk2"
          and an.page_view(slot)["grid"] == {"columns": 6, "rows": 6, "device": "mk2"},
          "--layout mk2: a 6 x 6 mk2 preset")
    an.source_layout(slot, "mini")
    an.source_load(slot, HARP, timeout_ms=60000 * SLOW)
    view = an.page_view(slot)
    pages = an.pages(slot)
    keyboard = [c for c in view["controls"] if c["name"].startswith("HARMONY KEYBOA")]
    check(pages["device"] == "mini" and len(pages["pages"]) == 9
          and view["grid"] == {"columns": 4, "rows": 2, "device": "mini"}
          and keyboard and keyboard[0]["cell"] == {"row": 1, "column": 1}
          and keyboard[0]["span"]["columns"] == 4 and keyboard[0]["hasSwitchCallback"],
          "--layout mini: a 4 x 2 Mini preset, 9 pages, its keyboard over the upper row with "
          "a switch callback: %s" % (keyboard[:1] and {k: keyboard[0][k] for k in
                                                        ("cell", "span", "inputs")}))
    check([b["controlId"] is not None for b in view["buttons"]] == [True] * 4,
          "its four context buttons: %s" % view["buttons"])
    an.switch_pot(slot, 3, True)
    an.switch_pot(slot, 3, False)
    check(wait_for(lambda: an.pages(slot)["current"] == 7, 2),
          "a push on knob 3: the Mini's first Config page (7): %s" % an.pages(slot)["current"])
    an.source_layout(slot, "auto")
    an.source_unload(slot, timeout_ms=30000 * SLOW)


PAGESWITCH = HERE / "fixtures" / "pageswitch" / "pageswitch.epr"


def test_page_switches(an, work):
    """anton_switch_control (API 12): a knob push to a control of any page;
    ANTON_VIEW_PAGE_SWITCHED for every way a script switches its pages, in
    the background and on screen: exactly one, with the slot and the page,
    soon, the current page view then on it; none for a host's page views of
    other pages, nor for a switch that changes nothing."""
    print("-- switch callbacks by control, script page switches (tests/fixtures/pageswitch)")
    slot = 47
    an.read_log()
    an.source_load(slot, PAGESWITCH, timeout_ms=60000 * SLOW)
    check(an.pages(slot)["current"] == 1, "loaded on page 1")
    view = {c["id"]: c for c in an.page_view(slot, 1)["controls"]}
    view.update({c["id"]: c for c in an.page_view(slot, 2)["controls"]})
    check(view[2]["hasSwitchCallback"] and view[4]["hasSwitchCallback"]
          and not view[3]["hasSwitchCallback"], "hasSwitchCallback: SW1 (page 1), SW2 (page 2)")

    def switches(expected, seconds=2):
        lines = []

        def poll():
            lines.extend(l[2].split("ps switch ")[1] for l in an.read_log()[0]
                         if "ps switch " in l[2])
            return len(lines) >= expected
        wait_for(poll, seconds)
        time.sleep(0.1)
        poll()
        return lines

    def events(seconds):
        found = []
        deadline = time.time() + seconds * SLOW
        while time.time() < deadline:
            found += [e for e in an.read_view()[0] if e[0] == slot]
            time.sleep(0.01)
        return found

    def no_page_switch(where):
        time.sleep(0.25)
        got = [e for e in events(0.3) if e[1] == z.ANTON_VIEW_PAGE_SWITCHED]
        check(not got and an.pages(slot)["current"] == 1,
              "%s: no PAGE_SWITCHED, still page 1: %s" % (where, got))

    def pushes(where):
        an.read_log()
        an.read_view()
        an.switch_control(slot, 4, 2, True)
        an.switch_control(slot, 4, 2, False)
        an.switch_pot(slot, 2, True)
        got = switches(3)
        check(got == ["4 type 1 id 1 value value page 1", "4 type 3 id 1 value value page 1",
                      "2 type 1 id 1 value value page 1"],
              "%s: SW2 of page 2 pushed and let go by id while page 1 is current, the "
              "page's knob 2 (SW1) by anton_switch_pot: %s" % (where, got))
        for what, code, call in (
                ("a pot that is no input of SW2", z.ANTON_EINVAL,
                 lambda: an.switch_control(slot, 4, 5, True)),
                ("pot 13", z.ANTON_EINVAL, lambda: an.switch_control(slot, 4, 13, True)),
                ("no switch callback (PLAIN)", z.ANTON_EREFUSED,
                 lambda: an.switch_control(slot, 3, 3, True)),
                ("no control 99", z.ANTON_EREFUSED, lambda: an.switch_control(slot, 99, 1, True))):
            ok, text = expect_error(code, call)
            check(ok, "%s: anton_switch_control, %s: %s (%s)" % (where, what, code, text))
        an.page_view(slot, 2)
        an.page_view(slot, 3)
        no_page_switch("%s: pushes by id, page views of pages 2 and 3" % where)

    # value of CMD: the way (tens: 1 pages.display, 2 commands.run
    # switchPage, 3 switchPageNext, 4 switchPagePrev, 5 pages.display from
    # a timer, 6 pages.display twice), the page (units); the page after it
    ways = ((12, 2, "pages.display(2)"), (23, 3, "commands.run(\"switchPage\", 3)"),
            (40, 2, "commands.run(\"switchPagePrev\")"), (30, 3, "commands.run(\"switchPageNext\")"),
            (51, 1, "pages.display(1) from schedule.after"), (62, 2, "pages.display(2) twice"),
            (81, 2, "pages.display of the current page"),
            (71, 2, "pages.setActiveControlSet (no page switch)"),
            (93, 2, "pages.display(3) and back to 1"))

    def script_switches(where):
        latencies = []
        page = an.pages(slot)["current"]
        an.read_view()
        for value, expected, what in ways:
            an.read_view()
            t = time.time()
            # way 9 goes back to page 1: on page 2 that is a switch to 1
            if value == 93:
                expected = 1
            an.set_value(slot, 1, value, "value")
            arrived = []

            def poll():
                arrived.extend(e for e in an.read_view()[0] if e[0] == slot)
                return any(e[1] == z.ANTON_VIEW_PAGE_SWITCHED for e in arrived)
            if expected != page:
                wait_for(poll, 1)
                latency = time.time() - t
                arrived += events(0.25)
            else:
                arrived += events(0.4)
                latency = None
            switched = [e for e in arrived if e[1] == z.ANTON_VIEW_PAGE_SWITCHED]
            if expected != page:
                latencies.append(latency)
                check(switched == [(slot, z.ANTON_VIEW_PAGE_SWITCHED, expected, 0)]
                      and latency < 0.2 * SLOW,
                      "%s: %s: one PAGE_SWITCHED to page %d in %.0f ms: %s"
                      % (where, what, expected, latency * 1000, switched))
            else:
                check(not switched, "%s: %s: no PAGE_SWITCHED: %s" % (where, what, switched))
            current = an.page_view(slot, 0)["page"]["id"]
            check(current == expected and an.pages(slot)["current"] == expected,
                  "%s: %s: the current page view and anton_pages on page %d: %d"
                  % (where, what, expected, current))
            page = expected
        # back to page 1 for the next round
        if page != 1:
            an.set_value(slot, 1, 11, "value")
            wait_for(lambda: an.pages(slot)["current"] == 1, 1)
        an.set_value(slot, 1, 0, "value")
        an.set_value(slot, 5, 0, "value")
        time.sleep(0.3)
        an.read_view()
        return latencies

    pushes("background")
    latencies = script_switches("background")
    print("     background latencies: %s ms" % [round(l * 1000) for l in latencies])

    # on screen
    an.source_foreground(slot, timeout_ms=10000 * SLOW)
    time.sleep(0.3)
    got = [e for e in events(0.2) if e[1] == z.ANTON_VIEW_PAGE_SWITCHED]
    check(not got, "brought on screen on page 1: no PAGE_SWITCHED: %s" % got)
    pushes("on screen")
    latencies = script_switches("on screen")
    print("     on screen latencies: %s ms" % [round(l * 1000) for l in latencies])

    # a switch right after the moves on and off the screen is not lost
    an.source_foreground(-1, timeout_ms=10000 * SLOW)
    an.set_value(slot, 1, 12, "value")
    got = [e for e in events(0.5) if e[1] == z.ANTON_VIEW_PAGE_SWITCHED]
    check(got == [(slot, z.ANTON_VIEW_PAGE_SWITCHED, 2, 0)],
          "off screen again, at once to page 2: one PAGE_SWITCHED: %s" % got)
    an.source_foreground(slot, timeout_ms=10000 * SLOW)
    an.set_value(slot, 5, 11, "value")
    got = [e for e in events(0.5) if e[1] == z.ANTON_VIEW_PAGE_SWITCHED]
    check(got == [(slot, z.ANTON_VIEW_PAGE_SWITCHED, 1, 0)],
          "on screen again, at once back to page 1: one PAGE_SWITCHED: %s" % got)
    an.source_foreground(-1, timeout_ms=10000 * SLOW)
    an.source_unload(slot, timeout_ms=30000 * SLOW)


DETAIL = HERE / "fixtures" / "detail" / "detail.epr"


def test_detail_pages(an, work):
    """Detail pages and the long press (API next, S1b-1;
    docs/native-sequencer-plan.md §8): a page marked "detail" is listed so
    and kept out of navigation; a Custom control's touch callback hears
    ANTON_TOUCH_LONG and opens the detail with pages.showDetail; the page
    view's "overlay", ANTON_VIEW_OVERLAY once per open and close, the detail
    page's own view with the knobs, anton_turn_pot on its controls while it
    is open and on the page's after; anton_detail_close, the panel's Close
    pad, a script's closeDetail, a page switch (the close before the
    PAGE_SWITCHED), refusals; in the background and on screen; kept across
    moves on and off the screen; closed by a reload, a state restore and an
    unload."""
    print("-- detail pages and the long press (tests/fixtures/detail)")
    slot = 48
    STEPS, LEVEL, CMD, NOTE, GATE, CLOSE = 1, 2, 3, 10, 12, 13
    an.read_log()
    an.source_load(slot, DETAIL, timeout_ms=60000 * SLOW)
    check(lua_lines(an, "detail fixture ready LONG=4"), "Lua's LONG is 4 (ANTON_TOUCH_LONG %d)"
          % z.ANTON_TOUCH_LONG)
    listed = {p["id"]: p for p in an.pages(slot)["pages"]}
    check(listed[2].get("detail") is True and "detail" not in listed[1]
          and "detail" not in listed[3], "anton_pages: page 2 \"detail\": true, 1 and 3 not")
    view = an.page_view(slot, 0)
    check(view["overlay"] is None and {p["id"]: p.get("detail") for p in view["pages"]}[2],
          "the page view: \"overlay\": null, page 2 listed as a detail page")

    def overlays(count, seconds=1.0):
        found = []

        def poll():
            found.extend(e for e in an.read_view()[0]
                         if e[0] == slot and e[1] in (z.ANTON_VIEW_OVERLAY,
                                                      z.ANTON_VIEW_PAGE_SWITCHED))
            return len([e for e in found if e[1] == z.ANTON_VIEW_OVERLAY]) >= count
        wait_for(poll, seconds * SLOW)
        time.sleep(0.25 * SLOW)
        poll()
        return found

    def value(control, page):
        c = next(c for c in an.page_view(slot, page)["controls"] if c["id"] == control)
        return c["values"][0]["value"]

    def cmd(v):
        """CMD set to v (a script action), its function waited for (a value
        function runs at the next repaint pass, with the latest value), then
        back to 0: the script's lines"""
        lines = []

        def poll():
            lines.extend(line[2] for line in an.read_log()[0] if "detail " in line[2])
            return any(("detail cmd %d " % v) in line for line in lines)
        an.set_value(slot, CMD, v, "value")
        wait_for(poll, 2 * SLOW)
        an.set_value(slot, CMD, 0, "value")
        return lines

    def opened(where, how):
        got = overlays(1)
        check(got == [(slot, z.ANTON_VIEW_OVERLAY, 2, 1)],
              "%s: %s: one OVERLAY open of page 2: %s" % (where, how, got))
        overlay = an.page_view(slot, 0)["overlay"]
        check(overlay and overlay["page"] == 2 and overlay["name"] == "STEP"
              and len(overlay["bounds"]) == 4 and overlay["cell"] == {"row": 3, "column": 2}
              and overlay["span"] == {"columns": 3, "rows": 2} and overlay["controlSetId"] == 2,
              "%s: the overlay in the current page view: %s" % (where, overlay))
        return overlay

    def closed(where, how, extra=()):
        got = overlays(1)
        want = [(slot, z.ANTON_VIEW_OVERLAY, 2, 0)] + list(extra)
        check(got == want, "%s: %s: one OVERLAY close of page 2%s: %s"
              % (where, how, " then PAGE_SWITCHED" if extra else "", got))
        check(an.page_view(slot, 0)["overlay"] is None, "%s: %s: \"overlay\": null"
              % (where, how))

    def turned(pot, steps=8):
        an.turn_pot(slot, pot, steps, z.ANTON_POT_KNOB_STEPS)
        time.sleep(0.1 * SLOW)

    def round_(where):
        an.read_view()
        an.read_log()
        # a tap: DOWN, UP, CLICK; no detail
        for event in (z.ANTON_TOUCH_DOWN, z.ANTON_TOUCH_UP, z.ANTON_TOUCH_CLICK):
            an.touch_control(slot, STEPS, event, 20, 20)
        lines = lua_lines(an, "detail lit")
        check(lines and not overlays(1, 0.3) and an.page_view(slot, 0)["overlay"] is None,
              "%s: a tap toggles the widget (%s), no detail" % (where, lines))
        # a long press: DOWN, LONG, UP
        an.read_log()
        for event in (z.ANTON_TOUCH_DOWN, z.ANTON_TOUCH_LONG, z.ANTON_TOUCH_UP):
            an.touch_control(slot, STEPS, event, 20, 20)
        lines = lua_lines(an, "lua: detail ")
        time.sleep(0.1 * SLOW)
        lines += [line[2] for line in an.read_log()[0] if "lua: detail " in line[2]]
        check([line.split("lua: ")[-1] for line in lines]
              == ["detail touch 1", "detail touch 4", "detail change 2 0", "detail show true",
                  "detail touch 3"],
              "%s: DOWN, LONG (pages.showDetail(2): onDetailChange(2, 0)), UP: %s"
              % (where, lines))
        overlay = opened(where, "the long press")
        current = an.page_view(slot, 0)
        check(current["page"]["id"] == 1 and all(k["controlId"] is None for k in current["knobs"]),
              "%s: still page 1, its view names no knobs" % where)
        detail = an.page_view(slot, 2)
        knobs = {k["potId"]: k["controlId"] for k in detail["knobs"] if k["controlId"]}
        check(sorted(c["id"] for c in detail["controls"]) == [10, 11, 12, 13]
              and knobs == {2: 10, 3: 11, 4: 12, 10: 13}
              and all(c["cell"]["row"] in (3, 4) for c in detail["controls"]),
              "%s: the detail page's view: its controls in rows 3-4, the knobs theirs: %s"
              % (where, knobs))
        note = next(c for c in detail["controls"] if c["id"] == NOTE)
        check(note["values"][0]["text"] == "C-1", "%s: NOTE's formatter: %r"
              % (where, note["values"][0]["text"]))
        # the knobs: knob 4 turns GATE, not LEVEL
        level, gate = value(LEVEL, 1), value(GATE, 2)
        an.read_log()
        turned(4)
        check(value(GATE, 2) > gate and value(LEVEL, 1) == level and lua_lines(an, "detail gate"),
              "%s: knob 4 turns the panel's GATE (%s -> %s, its value function ran), not LEVEL"
              % (where, gate, value(GATE, 2)))
        # closed by the host: the script hears it (pages.onDetailChange)
        an.read_log()
        an.detail_close(slot)
        closed(where, "anton_detail_close")
        check(lua_lines(an, "detail change 0 2"), "%s: pages.onDetailChange(0, 2) for the "
              "host's close" % where)
        ok, text = expect_error(z.ANTON_EREFUSED, an.detail_close, slot)
        check(ok, "%s: anton_detail_close with none shown: EREFUSED (%s)" % (where, text))
        level = value(LEVEL, 1)
        turned(4)
        check(value(LEVEL, 1) > level, "%s: knob 4 back on the page's LEVEL (%s -> %s)"
              % (where, level, value(LEVEL, 1)))
        # the script: refusals, its own show and close, the Close pad
        lines = cmd(3) + cmd(6)
        check(any("detail show3 false" in line for line in lines)
              and any("detail isDetail true false" in line for line in lines),
              "%s: pages.showDetail(3) refused (no detail page), page:isDetail(): %s"
              % (where, lines))
        check(not overlays(1, 0.3), "%s: no OVERLAY for a refusal" % where)
        cmd(1)
        opened(where, "pages.showDetail from a value function")
        cmd(2)
        closed(where, "pages.closeDetail")
        cmd(1)
        opened(where, "pages.showDetail again")
        an.read_log()
        an.set_value(slot, CLOSE, 1, "value")
        check(lua_lines(an, "detail close true"), "%s: the panel's Close pad closes it" % where)
        an.set_value(slot, CLOSE, 0, "value")
        closed(where, "the Close pad")
        # a page switch closes it: the close before the PAGE_SWITCHED
        cmd(1)
        opened(where, "shown before a page switch")
        cmd(4)
        closed(where, "pages.display(3)", [(slot, z.ANTON_VIEW_PAGE_SWITCHED, 3, 0)])
        cmd(5)
        time.sleep(0.3 * SLOW)
        an.read_view()
        return overlay

    round_("background")
    an.source_foreground(slot, timeout_ms=10000 * SLOW)
    time.sleep(0.3 * SLOW)
    round_("on screen")
    # kept across moves on and off the screen, no events for the moves
    cmd(1)
    opened("on screen", "shown before the moves")
    an.read_log()
    an.source_foreground(-1, timeout_ms=10000 * SLOW)
    time.sleep(0.3 * SLOW)
    an.source_foreground(slot, timeout_ms=10000 * SLOW)
    time.sleep(0.3 * SLOW)
    got = overlays(1, 0.3)
    overlay = an.page_view(slot, 0)["overlay"]
    changes = [line[2] for line in an.read_log()[0] if "detail change" in line[2]]
    check(not got and overlay and overlay["page"] == 2 and not changes,
          "off the screen and back: still shown, no OVERLAY, no onDetailChange: %s %s %s"
          % (got, overlay, changes))
    level, gate = value(LEVEL, 1), value(GATE, 2)
    turned(4)
    check(value(GATE, 2) > gate and value(LEVEL, 1) == level,
          "back on screen: knob 4 still the panel's GATE")
    an.read_log()
    an.source_load(slot, DETAIL, timeout_ms=60000 * SLOW)
    closed("on screen", "a reload")
    # the panel's window deleted while the old preset lives: in the switch
    # off the screen, before the park slot loads, not at the next 1 ms task
    # (the old preset could have ended by then: its momentary Close pad's
    # destructor read the freed preset and map, the Alpine CI's segfault)
    lines = [line[2] for line in an.read_log()[0]]

    def first(needle):
        return next((i for i, text in enumerate(lines) if needle in text), len(lines))
    deleted, park, ended = (first("detail page 2: its window deleted"),
                            first("loadPresetById: "), first("end: slot %d ended" % (slot + 1)))
    check(deleted < park < ended, "on screen, a reload: the panel's window deleted in the switch "
          "off the screen (log lines %d, %d, %d: deleted, the park slot loaded, the old preset "
          "ended)" % (deleted, park, ended))
    level = value(LEVEL, 1)
    turned(4)
    check(value(LEVEL, 1) > level, "on screen, reloaded: knob 4 on the page's LEVEL")
    cmd(1)
    opened("on screen", "shown before the move off the screen")
    an.source_foreground(-1, timeout_ms=10000 * SLOW)
    # a state restore and a reload close it
    state = work / "detail-state.json"
    an.state_get(slot, state)
    an.state_set(slot, state, timeout_ms=60000 * SLOW)
    closed("background", "a state restore")
    cmd(1)
    opened("background", "shown before a reload")
    an.source_load(slot, DETAIL, timeout_ms=60000 * SLOW)
    closed("background", "a reload")
    cmd(1)
    opened("background", "shown before the unload")
    an.source_unload(slot, timeout_ms=30000 * SLOW)
    got = overlays(1)
    check(got == [(slot, z.ANTON_VIEW_OVERLAY, 2, 0)], "the unload: an OVERLAY close: %s" % got)


def test_groups(an, work):
    """The page view's groups, live, and ANTON_VIEW_CONTROLS_CHANGED for a
    script's group changes (the structure hash covers the groups)."""
    print("-- groups (tests/fixtures/groups)")
    slot = 40
    an.read_view()
    an.source_load(slot, GROUPS, timeout_ms=60000 * SLOW)
    check(view_events_of(an, slot, z.ANTON_VIEW_CONTROLS_CHANGED, 2),
          "the load: controls changed for slot %d" % slot)
    time.sleep(0.3)
    an.read_view()

    def groups(page=0):
        return {g["id"]: g for g in an.page_view(slot, page)["groups"]}

    first = groups()
    check(first == {
        1: {"id": 1, "name": "OSC", "color": "FFFFFF", "variant": "default", "visible": True,
            "bounds": [14, 96, 325, 81], "cell": {"row": 2, "column": 1},
            "span": {"columns": 2, "rows": 1}},
        2: {"id": 2, "name": "FILTER", "color": "F49500", "variant": "highlighted",
            "visible": True, "bounds": [348, 96, 158, 16], "cell": {"row": 2, "column": 3},
            "span": {"columns": 1, "rows": 1}}},
        "the file's groups of page 1 (not page 2's): %s" % first)
    check(list(groups(2)) == [3], "page 2: its own group")
    check(not view_events_of(an, slot, z.ANTON_VIEW_CONTROLS_CHANGED, 0.4),
          "no change, no controls changed")

    def step(n, label, page=0):
        an.read_view()
        an.set_value(slot, 1, n, "value")
        events = view_events_of(an, slot, z.ANTON_VIEW_CONTROLS_CHANGED, 2)
        now = groups(page)
        check(events, "%s (STEP %d): controls changed for slot %d" % (label, n, slot))
        return now

    now = step(1, "renamed and recoloured")
    check(now[1]["name"] == "OSC 1" and now[1]["color"] == "FF0000" and now[1]["visible"]
          and now[2] == first[2], "the view has it: %s" % now[1])
    now = step(2, "hidden")
    check(not now[1]["visible"] and now[1]["name"] == "OSC 1", "the view has it: %s" % now[1])
    now = step(3, "setBounds")
    check(now[2]["bounds"] == [521, 186, 325, 171] and now[2]["cell"] == {"row": 3, "column": 4}
          and now[2]["span"] == {"columns": 2, "rows": 2}, "the view has it: %s" % now[2])
    now = step(4, "setSlot(1, 1, 0) in the background")
    check(now[2]["bounds"] == [14, 6, 158, 16] and now[2]["cell"] == {"row": 1, "column": 1}
          and now[2]["span"] == {"columns": 1, "rows": 1}, "the view has it: %s" % now[2])
    now = step(5, "another page's group renamed", page=2)
    check(now[3]["name"] == "STILL FAR", "page 2's view has it: %s" % now[3])
    # on screen: the window's setters (and its 7E 62: CHANGED too)
    an.source_foreground(slot, timeout_ms=10000 * SLOW)
    time.sleep(0.3)
    an.read_view()
    an.set_value(slot, 1, 6, "value")
    events = []

    def poll():
        got, _ = an.read_view()
        events.extend(e[1] for e in got if e[0] == slot)
        return z.ANTON_VIEW_CONTROLS_CHANGED in events and z.ANTON_VIEW_CHANGED in events
    wait_for(poll, 2)
    now = groups()
    check(z.ANTON_VIEW_CONTROLS_CHANGED in events and z.ANTON_VIEW_CHANGED in events
          and now[2]["variant"] == "default",
          "on screen, setVariant(0): controls changed and changed (%s), the view has it: %s"
          % (sorted(set(events)), now[2]))
    now = step(7, "on screen, shown again")
    check(now[1]["visible"] and now[1]["name"] == "OSC 1", "the view has it: %s" % now[1])
    an.source_foreground(-1, timeout_ms=10000 * SLOW)
    an.source_unload(slot, timeout_ms=30000 * SLOW)
    an.read_view()


def frame_of(an, slot, control):
    data, generation = an.widget_frame(slot, control)
    return (zw.decode(data) if data else None), generation, data


def texts_of(dl):
    return [op.fields["text"] for op in dl.ops if op.name == "text"] if dl else []


def next_frame(an, slot, control, after, seconds=2, until=None):
    """The widget's frame once its generation is past after (and until(dl) holds)."""
    def newer():
        dl, generation, data = frame_of(an, slot, control)
        if generation > after and (until is None or until(dl)):
            return dl, generation, data
        return None
    return wait_for(newer, seconds) or frame_of(an, slot, control)


def frames_ready(an, seconds):
    events = []
    deadline = time.time() + seconds * SLOW
    while time.time() < deadline:
        events += [e for e in an.read_view()[0] if e[1] == z.ANTON_VIEW_FRAME_READY]
        time.sleep(0.02)
    return events


def cell_ops(dl, x, y):
    """The rect ops (and their colours) covering the logical point x, y."""
    found, colour = [], None
    for op in dl.ops:
        if op.name == "setColor":
            colour = op.fields["argb"]
        elif op.name in ("rect", "fillRect", "line") and op.fields.get("w", 0) < 100:
            f = op.fields
            if op.name == "line" or (f["x"] <= x < f["x"] + f["w"] and f["y"] <= y < f["y"] + f["h"]):
                found.append((op.name, tuple(round(v) for v in f.values()), colour))
    return found


def test_widgets(an, work, grids):
    print("-- Lua widgets (L3): the widget fixture in slot 20, %s in slot 21"
          % " then ".join(g["name"] for g in grids))
    wslot, eslot = 20, 21
    an.source_load(wslot, WIDGETS, timeout_ms=60000 * SLOW)
    view = an.page_view(wslot)
    check({c["id"]: (c["custom"], c["hasPaint"]) for c in view["controls"]}
          == {1: (True, True), 2: (True, True), 3: (True, False)},
          "page view: custom and hasPaint")
    check({c["id"]: (c["hasPotCallback"], c["hasTouchCallback"]) for c in view["controls"]}
          == {1: (False, False), 2: (True, True), 3: (False, False)},
          "page view: hasPotCallback and hasTouchCallback (PAD has both, PIXELS and PLAIN "
          "neither): %s" % {c["id"]: (c["hasPotCallback"], c["hasTouchCallback"])
                             for c in view["controls"]})

    # errors
    for what, code, call in (
            ("no paint callback", z.ANTON_EREFUSED, lambda: an.request_paint(wslot, 3)),
            ("no such control", z.ANTON_EREFUSED, lambda: an.request_paint(wslot, 99)),
            ("watch without a paint callback", z.ANTON_EREFUSED, lambda: an.widget_watch(wslot, 3)),
            ("control 0", z.ANTON_EINVAL, lambda: an.request_paint(wslot, 0)),
            ("no source", z.ANTON_ENOSOURCE, lambda: an.request_paint(30, 1)),
            ("no touch callback", z.ANTON_EREFUSED,
             lambda: an.touch_control(wslot, 1, z.ANTON_TOUCH_DOWN, 1, 1)),
            ("touch event 9", z.ANTON_EINVAL, lambda: an.touch_control(wslot, 2, 9, 1, 1)),
            ("a knob that is not an input", z.ANTON_EREFUSED,
             lambda: an.pot_control(wslot, 2, 1, z.ANTON_POT_CHANGE, 1)),
            ("no knob callback", z.ANTON_EREFUSED,
             lambda: an.pot_control(wslot, 1, 1, z.ANTON_POT_CHANGE, 1)),
            ("pot 13", z.ANTON_EINVAL, lambda: an.pot_control(wslot, 2, 13, z.ANTON_POT_CHANGE, 1))):
        ok, text = expect_error(code, call)
        check(ok, "%s: %s (%s)" % (what, z.ERROR_NAMES[code], text))
    check(an.widget_frame(wslot, 2) == (b"", 0), "no frame before the first paint")

    # a paint recorded
    an.read_view()
    an.request_paint(wslot, 2)
    dl, generation, data = frame_of(an, wslot, 2)
    check(dl and dl.version == 1 and (dl.width, dl.height) == (146, 146) and generation == 1
          and not dl.bitmap and dl.declared == len(dl.ops) and not dl.unknown,
          "PAD recorded: version 1, 146 x 146, generation 1, %d ops, %d bytes"
          % (len(dl.ops), len(data)))
    names = [op.name for op in dl.ops]
    check(names[:3] == ["clear", "setColor", "setColor"] and dl.ops[0].fields["palette"]
          == zw.PALETTE_BACKGROUND and "fillRoundRect" in names,
          "cleared to the background (palette %d) first: %s" % (dl.ops[0].fields["palette"],
                                                               names[:6]))
    colours = [op.fields for op in dl.ops if op.name == "setColor"]
    check(any(c["argb"] == 0xFFFFFFFF and c["palette"] == 0 for c in colours)
          and any(c["argb"] == 0xFF303030 and c["palette"] == zw.PALETTE_NONE for c in colours),
          "colours as ARGB, WHITE with its palette index, 0x303030 with none")
    texts = texts_of(dl)
    check(texts == ["ON 0 LEVEL 0", "T -", "P -"], "its text: %s" % texts)
    centred = next(op.fields for op in dl.ops if op.name == "text")
    check(centred["align"] == 1 and centred["pens"][0] == (138 - centred["textWidth"]) // 2
          and centred["family"] in (0, 1, 2, 3) and centred["pixelSize"] > 0
          and len(centred["pens"]) == len(centred["bytes"]),
          "text laid out by the firmware's metrics: width %d, centred at %d, face %d/%d/%gpx"
          % (centred["textWidth"], centred["pens"][0], centred["family"], centred["weight"],
             centred["pixelSize"]))
    events = frames_ready(an, 0.3)
    check(events == [(wslot, z.ANTON_VIEW_FRAME_READY, 1, 2)], "one FRAME_READY: %s" % events)
    (work / "widgets").mkdir(exist_ok=True)
    (work / "widgets" / "pad.json").write_text(zw.to_json(data, indent=1))
    check(json.loads(zw.to_json(data))["ops"][0]["op"] == "clear", "the JSON dump")

    # the op cap
    an.request_paint(wslot, 1)
    dl, generation, data = frame_of(an, wslot, 1)
    bitmap = dl.ops[0].fields if dl and dl.ops else {}
    check(dl and dl.bitmap and len(dl.ops) == 1 and dl.ops[0].name == "bitmap"
          and (bitmap["pixelWidth"], bitmap["pixelHeight"]) == (146, 90)
          and (bitmap["w"], bitmap["h"]) == (146, 90),
          "PIXELS (5000 drawPixel calls) over the cap of 4096: one 1x bitmap of 146 x 90")

    def pixel(x, y):
        argb = int.from_bytes(bitmap["pixels"][4 * (y * 146 + x):4 * (y * 146 + x) + 4], "little")
        return (argb >> 16) & 255, (argb >> 8) & 255, argb & 255
    want = (round(40 * 2.5), 10 * 5, 128)
    got = pixel(60, 30)
    check(pixel(5, 5) == (0, 0, 0) and all(abs(a - b) <= 8 for a, b in zip(got, want)),
          "rasterised by the 1x renderer: background %s, pixel (60, 30) %s ~ %s"
          % (pixel(5, 5), got, want))
    stats = an.stats()["widgets"]
    check(stats["bitmaps"] >= 1 and stats["largestOps"] >= 5000, "stats: %s" % stats)

    # the visible set: touches through the callback, read back from the frame
    an.widget_watch(wslot, 2)
    dl, generation, _ = frame_of(an, wslot, 2)
    check(generation == 2, "watched: recorded at once (generation %d)" % generation)
    an.touch_control(wslot, 2, z.ANTON_TOUCH_DOWN, 30.4, 40.6)
    dl, g, _ = next_frame(an, wslot, 2, generation, until=lambda d: "T 1 0 30 41 30 41" in texts_of(d))
    check("T 1 0 30 41 30 41" in texts_of(dl) and g > generation,
          "DOWN at (30.4, 40.6): the callback had type 1, (30, 41), touchDown (30, 41); "
          "repaint() made generation %d" % g)
    circles = [op.fields for op in dl.ops if op.name == "fillEllipse"]
    check(circles and (circles[-1]["cx"], circles[-1]["cy"]) == (30, 41), "drawn where touched")
    generation = g
    an.touch_control(wslot, 2, z.ANTON_TOUCH_MOVE, 50, 60)
    an.touch_control(wslot, 2, z.ANTON_TOUCH_UP, 50, 60)
    an.read_values()
    an.touch_control(wslot, 2, z.ANTON_TOUCH_CLICK, 50, 60)
    values = collect_values(an, 2, lambda e: e[0] == wslot and e[1] == 2 and e[2] == "value")
    check(any(e[:4] == (wslot, 2, "value", 1) for e in values),
          "CLICK: the script toggled its value (%s)" % [e[:4] for e in values])
    dl, g, _ = next_frame(an, wslot, 2, generation,
                          until=lambda d: "T 5 0 50 60 30 41" in texts_of(d)
                          and "ON 1 LEVEL 0" in texts_of(d))
    check("T 5 0 50 60 30 41" in texts_of(dl) and "ON 1 LEVEL 0" in texts_of(dl),
          "MOVE, UP, CLICK: touchDown stays the DOWN's; the frame shows it: %s" % texts_of(dl))
    generation = g

    # knobs
    an.read_values()
    an.pot_control(wslot, 2, 2, z.ANTON_POT_CHANGE, 5)
    values = collect_values(an, 2, lambda e: e[0] == wslot and e[2] == "level")
    dl, g, _ = next_frame(an, wslot, 2, generation,
                          until=lambda d: "P 2 1 level 5" in texts_of(d))
    check(any(e[:4] == (wslot, 2, "level", 5) for e in values) and "P 2 1 level 5" in texts_of(dl)
          and "ON 1 LEVEL 5" in texts_of(dl),
          "a turn of pot 2 by 5: the pot callback (id 1, valueId level, delta 5) set level 5")
    generation = g
    # knob steps, scaled as the unit's knob: level (0-127, a span of 127) spans its range in
    # 300 degrees, 53.3 steps of 1/64 turn: 10 steps are 23.8 values (23, the rest banked);
    # after a touch's end (nothing banked) 3 fine steps (1/512 turn) are 0.89 of a value,
    # banked, 3 more make one
    an.read_values()
    an.pot_control(wslot, 2, 2, z.ANTON_POT_TURN, 10)
    values = collect_values(an, 2, lambda e: e[0] == wslot and e[2] == "level" and e[3] == 28)
    dl, g, _ = next_frame(an, wslot, 2, generation, until=lambda d: "P 2 1 level 23" in texts_of(d))
    check(any(e[:4] == (wslot, 2, "level", 28) for e in values) and "P 2 1 level 23" in texts_of(dl),
          "ANTON_POT_TURN by 10 knob steps: the callback's delta 23 (the unit's scale), level 28 "
          "%s %s" % ([e[:4] for e in values], texts_of(dl)))
    generation = g
    an.pot_control(wslot, 2, 2, z.ANTON_POT_TOUCH_UP)
    an.read_values()
    an.pot_control(wslot, 2, 2, z.ANTON_POT_TURN_FINE, 3, timeout_ms=2000)
    early = collect_values(an, 0.3)
    an.pot_control(wslot, 2, 2, z.ANTON_POT_TURN_FINE, 3, timeout_ms=2000)
    values = collect_values(an, 2, lambda e: e[0] == wslot and e[2] == "level" and e[3] == 29)
    check(not any(e[0] == wslot and e[2] == "level" for e in early)
          and any(e[:4] == (wslot, 2, "level", 29) for e in values),
          "ANTON_POT_TURN_FINE after a touch's end: 3 fine steps banked, 3 more one value (level 29)"
          " %s %s" % ([e[:4] for e in early], [e[:4] for e in values]))
    dl, g, _ = next_frame(an, wslot, 2, generation, until=lambda d: "P 2 1 level 1" in texts_of(d))
    generation = g
    ok, text = expect_error(z.ANTON_EREFUSED, an.pot_control, wslot, 1, 1, z.ANTON_POT_TURN, 1)
    check(ok, "ANTON_POT_TURN without a knob callback: EREFUSED (%s)" % text)
    an.pot_control(wslot, 2, 2, z.ANTON_POT_TOUCH_DOWN)
    dl, g, _ = next_frame(an, wslot, 2, generation, until=lambda d: "PT 1 1 level" in texts_of(d))
    check("PT 1 1 level" in texts_of(dl), "a touch of pot 2: the pot touch callback")
    generation = g

    # dirty by a value change alone (no repaint() in the script's path)
    an.set_value(wslot, 2, 77, "level")
    dl, g, _ = next_frame(an, wslot, 2, generation, until=lambda d: "ON 1 LEVEL 77" in texts_of(d))
    check("ON 1 LEVEL 77" in texts_of(dl), "a value change re-records the watched widget "
          "(generation %d)" % g)
    generation = g

    # the rate: a burst of touches, at most 30 frames a second
    t = time.time()
    for i in range(60):
        an.touch_control(wslot, 2, z.ANTON_TOUCH_MOVE, i, i, timeout_ms=0)
    an.touch_control(wslot, 2, z.ANTON_TOUCH_MOVE, 7, 7)
    time.sleep(0.25)
    dl, g, _ = next_frame(an, wslot, 2, generation,
                          until=lambda d: any(x.startswith("T 2 0 7 7") for x in texts_of(d)))
    elapsed = time.time() - t
    check(any(x.startswith("T 2 0 7 7") for x in texts_of(dl))
          and g - generation <= elapsed * 30 + 2,
          "61 repaint()s in %.2f s: %d frames (the rate: 30/s), the last one shown"
          % (elapsed, g - generation))
    generation = g

    # out of the visible set: not recorded on its own any more
    an.widget_watch(wslot, 2, False)
    an.set_value(wslot, 2, 12, "level")
    time.sleep(0.3)
    check(frame_of(an, wslot, 2)[1] == generation, "not watched: no new frame on a change")
    an.request_paint(wslot, 2)
    dl, g, _ = frame_of(an, wslot, 2)
    check(g == generation + 1 and "ON 1 LEVEL 12" in texts_of(dl),
          "request_paint still records it (generation %d)" % g)

    # an unknown op is skipped by the decoder
    raw = bytearray(data)
    unknown = (0x7F).to_bytes(2, "little") + b"\0\0" + (12).to_bytes(4, "little") + bytes(12)
    patched = bytes(raw[:16]) + unknown + bytes(raw[16:])
    known = zw.decode(data)
    skipped = zw.decode(patched)
    check(len(skipped.unknown) == 1 and [o.name for o in skipped.ops if o.name != "unknown"]
          == [o.name for o in known.ops], "an unknown op (0x7F, 12 bytes) skipped by its length")

    for i, grid in enumerate(grids):
        pgen2, patterns = grid_widgets(an, work, grid, wslot, eslot)
        if i < len(grids) - 1:
            an.source_unload(eslot, timeout_ms=30000 * SLOW)

    # the frames go with the source
    an.source_unload(wslot, timeout_ms=30000 * SLOW)
    check(an.widget_frame(wslot, 2) == (b"", 0), "unloaded: its frames are gone")
    check(frame_of(an, eslot, patterns["id"])[1] >= pgen2, "the other source's stay")
    check(an.stats()["widgets"]["watched"] == 2, "its widgets left the visible set")
    an.source_unload(eslot, timeout_ms=30000 * SLOW)
    check(an.stats()["widgets"]["watched"] == 0, "none watched")


def grid_widgets(an, work, grid, wslot, eslot):
    """A step grid's widgets beside the widget fixture (in wslot): PATTERNS
    and QUICK MODE; FRAME_READY carries each source's slot; the theme's
    BACKGROUND; a touch toggling a step and a channel. Its frame generation
    after the touches and PATTERNS' page view entry."""
    name = grid["name"]
    print("-- Lua widgets: %s beside the fixture" % name)
    an.source_load(eslot, grid["path"], timeout_ms=60000 * SLOW)
    view = an.page_view(eslot)
    patterns = next(c for c in view["controls"] if c["name"] == "PATTERNS")
    quick = next(c for c in view["controls"] if c["name"] == "QUICK MODE")
    check(patterns["hasTouchCallback"] and patterns["hasPotCallback"],
          "%s's PATTERNS: touch and knob callbacks (%s, %s)"
          % (name, patterns["hasTouchCallback"], patterns["hasPotCallback"]))
    check(patterns["hasPaint"] and quick["hasPaint"], "%s's PATTERNS and QUICK MODE "
          "are widgets: %s, %s" % (name, patterns["bounds"], quick["bounds"]))
    an.read_view()
    an.widget_watch(eslot, patterns["id"])
    an.widget_watch(eslot, quick["id"])
    an.widget_watch(wslot, 2)
    an.touch_control(wslot, 2, z.ANTON_TOUCH_DOWN, 3, 3)
    events = frames_ready(an, 0.5)
    pairs = {(e[0], e[3]) for e in events}
    check({(eslot, patterns["id"]), (eslot, quick["id"]), (wslot, 2)} <= pairs
          and pairs <= {(eslot, patterns["id"]), (eslot, quick["id"]), (wslot, 2)}
          and all(e[2] == 1 for e in events),
          "FRAME_READY with each source's slot: %s" % sorted(pairs))
    pdl, pgen, pdata = frame_of(an, eslot, patterns["id"])
    check(pdl and (pdl.width, pdl.height) == tuple(patterns["bounds"][2:]),
          "PATTERNS: %d x %d, %d ops" % (pdl.width, pdl.height, len(pdl.ops)))
    (work / "widgets" / ("%s-patterns.edl" % grid["stem"])).write_bytes(pdata)
    # a widget's own background, filled with a literal 0x000000, is tagged
    # BACKGROUND (16) like the CLEAR, so a host's theme can remap it
    # (CH1 MOD's card painter: setColor(0x000000) + fillRect)
    card, card_name = grid["card"]
    an.request_paint(eslot, card, timeout_ms=10000)
    mdl, _, _ = frame_of(an, eslot, card)
    blacks = [op.fields["palette"] for op in (mdl.ops if mdl else [])
              if op.name == "setColor" and op.fields["argb"] & 0xFFFFFF == 0]
    check(blacks and all(p == zw.PALETTE_BACKGROUND for p in blacks),
          "%s's black (its own background) as palette BACKGROUND: %s" % (card_name, blacks[:5]))
    # a panel: the first drawing a dark fill covering the whole control
    # (PATTERNS fills itself with 0x101010) is tagged BACKGROUND too; a lit
    # accent colour is not
    panel = [op.fields["palette"] for op in pdl.ops
             if op.name == "setColor" and op.fields["argb"] & 0xFFFFFF == 0x101010]
    check(panel and all(p == zw.PALETTE_BACKGROUND for p in panel),
          "PATTERNS' panel colour 0x101010 as palette BACKGROUND: %s" % panel[:5])

    # a touch toggles a step: QUICK MODE to STEP (three taps), then a tap on
    # channel 1's second step cycles its override
    cells = sorted({(op.fields["x"], op.fields["w"]) for op in pdl.ops
                    if op.name in ("rect", "fillRect") and op.fields["y"] == 3
                    and op.fields["w"] < 100})
    x0, w0 = cells[1]
    sx, sy = x0 + w0 / 2, 20
    before = cell_ops(pdl, sx, sy)
    _, qgen, _ = frame_of(an, eslot, quick["id"])
    for _ in range(3):
        an.touch_control(eslot, quick["id"], z.ANTON_TOUCH_DOWN, 20, 20)
        an.touch_control(eslot, quick["id"], z.ANTON_TOUCH_UP, 20, 20)
    qdl, q, _ = next_frame(an, eslot, quick["id"], qgen, until=lambda d: "STEP" in " ".join(texts_of(d)))
    check("STEP" in " ".join(texts_of(qdl)), "QUICK MODE tapped three times: %s" % texts_of(qdl))
    an.touch_control(eslot, patterns["id"], z.ANTON_TOUCH_DOWN, sx, sy)
    an.touch_control(eslot, patterns["id"], z.ANTON_TOUCH_UP, sx, sy)
    an.touch_control(eslot, patterns["id"], z.ANTON_TOUCH_CLICK, sx, sy)
    pdl2, pgen2, _ = next_frame(an, eslot, patterns["id"], pgen,
                                until=lambda d: cell_ops(d, sx, sy) != before)
    after = cell_ops(pdl2, sx, sy)
    check(pgen2 > pgen and after != before,
          "a tap on step 2 of channel 1 (%.0f, %.0f): its cell changed (generation %d -> %d): "
          "%s -> %s" % (sx, sy, pgen, pgen2, before, after))
    # and a tap on the channel's label toggles the channel (a value)
    an.read_values()
    an.touch_control(eslot, patterns["id"], z.ANTON_TOUCH_DOWN, 10, 20)
    an.touch_control(eslot, patterns["id"], z.ANTON_TOUCH_UP, 10, 20)
    an.touch_control(eslot, patterns["id"], z.ANTON_TOUCH_CLICK, 10, 20)
    values = collect_values(an, 2, lambda e: e[0] == eslot and e[2] == "en1")
    check(any(e[0] == eslot and e[1] == patterns["id"] and e[2] == "en1" for e in values)
          and not any(e[0] == wslot for e in values),
          "a tap on channel 1's label: its en1 value toggled, slot %d's event: %s"
          % (eslot, [e[:4] for e in values if e[2] == "en1"]))
    an.widget_watch(wslot, 2, False)
    return pgen2, patterns


def purity_lines(log, slot):
    return [(level, text) for level, _, text in log
            if text.startswith("paint purity: slot %d " % slot)]


def fixture_line(text):
    """The line of the impure fixture's script that has text."""
    lines = IMPURE.with_suffix(".lua").read_text().splitlines()
    return next(i + 1 for i, line in enumerate(lines) if text in line)


def test_purity(an, work, lib, grids):
    print("-- paint purity (API 5): warn (the default) here, refuse and off in children")
    impure = an.stats()["widgets"]["impure"]
    painted = {(e["slot"], e["control"]): e["paints"] for e in impure["painted"]}
    check(impure["mode"] == "warn" and impure["total"] == 0 and impure["byControl"] == []
          and impure["paints"] > 0,
          "the suite so far (%s, the widget fixture: %d paints of %d widgets) "
          "made no impure call: %s" % (", ".join(p["name"] for p in lfo_presets() + grids),
                                       impure["paints"], len(painted),
                                       {k: impure[k] for k in ("total", "byApi")}))
    check(painted.get((20, 2), 0) > 0 and painted.get((20, 1), 0) > 0,
          "the widget fixture painted (pure): PIXELS %d, PAD %d"
          % (painted.get((20, 1), 0), painted.get((20, 2), 0)))

    for grid in grids:
        grid_purity(an, grid)
    impure_fixture(an, work, lib)


def grid_purity(an, grid):
    """A step grid: every widget of every page painted, its touch widgets
    touched and its knob widgets turned; no impure call (Euclidean: as the
    survey found)"""
    name = grid["name"]
    eslot = 23
    an.source_load(eslot, grid["path"], timeout_ms=60000 * SLOW)
    widgets = []
    for page in an.pages(eslot)["pages"]:
        for c in an.page_view(eslot, page["id"])["controls"]:
            if c["hasPaint"]:
                widgets.append(c)
    for c in widgets:
        an.request_paint(eslot, c["id"], timeout_ms=10000 * SLOW)
        w, h = c["bounds"][2:]
        if c["hasTouchCallback"]:
            for event in (z.ANTON_TOUCH_DOWN, z.ANTON_TOUCH_UP, z.ANTON_TOUCH_CLICK):
                an.touch_control(eslot, c["id"], event, w / 3, h / 3, timeout_ms=10000 * SLOW)
        if c["hasPotCallback"] and c["inputs"]:
            an.pot_control(eslot, c["id"], c["inputs"][0]["potId"], z.ANTON_POT_TURN, 3,
                           timeout_ms=10000 * SLOW)
        an.request_paint(eslot, c["id"], timeout_ms=10000 * SLOW)
    impure = an.stats()["widgets"]["impure"]
    mine = [e for e in impure["byControl"] if e["slot"] == eslot]
    paints = sum(e["paints"] for e in impure["painted"] if e["slot"] == eslot)
    check(len(widgets) >= grid["widgets"] and paints >= 2 * len(widgets),
          "%s: %d widgets on %d pages, %d paints" % (name, len(widgets),
                                                     len(an.pages(eslot)["pages"]), paints))
    expected = EUCLIDEAN_IMPURE_CALLS if grid is EUCLIDEAN_PRESET else 0
    check(sum(e["count"] for e in mine) == expected,
          "%s's paints: %d impure calls%s: %s"
          % (name, expected, ", as the survey found" if grid is EUCLIDEAN_PRESET else "", mine))
    an.source_unload(eslot, timeout_ms=30000 * SLOW)


def impure_fixture(an, work, lib):
    """the impure fixture (tests/fixtures/widgets/impure.*), warned here,
    refused and off in child runtimes"""
    # the impure fixture, warned: logged once per API, counted, the calls
    # go ahead
    slot = 22
    an.source_load(slot, IMPURE, timeout_ms=60000 * SLOW)
    time.sleep(0.3)
    an.read_log()
    an.read_values()
    for _ in range(3):
        an.request_paint(slot, 1, timeout_ms=10000 * SLOW)
    texts = texts_of(frame_of(an, slot, 1)[0])
    check(texts == ["BEFORE 3", "AFTER 3 403", "LABEL G3"],
          "warn: the calls went ahead (TARGET set to 3, the timer's period 403, group 1 "
          "relabelled G3), the paint drew to its end: %s" % texts)
    check([g["name"] for g in an.page_view(slot)["groups"]] == ["G3"],
          "warn: the group's label in the page view: %s" % an.page_view(slot)["groups"])
    values = [e for e in collect_values(an, 0.5) if e[0] == slot and e[1] == 2]
    check(values and values[-1][3] == 3 and all(e[5] == z.ANTON_ORIGIN_LUA for e in values),
          "TARGET's value events (coalesced), Lua's, the last 3: %s" % [e[:6] for e in values])
    log = []
    for _ in range(5):
        log += an.read_log()[0]
    lines = purity_lines(log, slot)
    expected = {"value:setValue": fixture_line("target:setValue"),
                "midi.sendControlChange": fixture_line("midi.sendControlChange"),
                "timer.setPeriod": fixture_line("timer.setPeriod"),
                "group:setLabel": fixture_line("group:setLabel")}
    check(len(lines) == 4 and all(level == z.ANTON_LOG_WARNING for level, _ in lines)
          and all(any(("control 1 paint calls %s at " % api) in text
                      and text.endswith(":%d (let through)" % line) for _, text in lines)
                  for api, line in expected.items()),
          "warn: one ANTON_LOG_WARNING per API for three paints, with the Lua line: %s"
          % [text for _, text in lines])
    impure = an.stats()["widgets"]["impure"]
    mine = {e["api"]: e for e in impure["byControl"] if e["slot"] == slot}
    check(impure["total"] == 12 and impure["byApi"] == {api: 3 for api in expected}
          and set(mine) == set(expected) and all(e["control"] == 1 and e["count"] == 3
                                                 for e in mine.values()),
          "anton_stats widgets.impure: total 12, byApi %s, byControl %s"
          % (impure["byApi"], [(e["control"], e["api"], e["count"], e["where"])
                               for e in mine.values()]))
    # a pure paint (it reads, draws, and repaints itself once): nothing
    an.request_paint(slot, 3, timeout_ms=10000 * SLOW)
    an.request_paint(slot, 3, timeout_ms=10000 * SLOW)
    time.sleep(0.2)
    log = an.read_log()[0]
    check(an.stats()["widgets"]["impure"]["total"] == 12 and not purity_lines(log, slot)
          and texts_of(frame_of(an, slot, 3)[0]) == ["PURE 0"],
          "PURE's paint, its own repaint included: no warning, nothing counted")
    an.source_unload(slot, timeout_ms=30000 * SLOW)

    # refuse and off: fresh runtimes
    for purity, name in ((z.ANTON_PAINT_PURITY_REFUSE, "refuse"), (z.ANTON_PAINT_PURITY_OFF, "off")):
        status, out, err = child(lib, "purity", [work, purity, IMPURE])
        path = work / ("child-purity-%d.json" % purity)
        if not check(status == 0 and path.exists(),
                     "%s: the child ran (exit %d) %s" % (name, status, err[-1500:])):
            continue
        r = json.loads(path.read_text())
        lines = purity_lines(r["log"], 0)
        target = [e for e in r["values"] if e[1] == 2]
        if purity == z.ANTON_PAINT_PURITY_REFUSE:
            period = r["texts"][1].split()[-1] if len(r["texts"]) == 3 else "?"
            check(r["texts"][:1] == ["BEFORE 2"] and r["texts"][1:2] == ["AFTER 0 " + period]
                  and r["texts"][2:] == ["LABEL FRAME"] and r["groups"] == ["FRAME"]
                  and period != "402" and target == [],
                  "refuse: the calls skipped (TARGET stays 0, no value event, the period "
                  "unchanged: %s, the group's label kept: %s), the paint still drew to its "
                  "end: %s" % (period, r["groups"], r["texts"]))
            check(len(lines) == 4 and all(level == z.ANTON_LOG_WARNING
                                          and text.endswith("(refused)") for level, text in lines),
                  "refuse: one warning per API, refused: %s" % [t for _, t in lines])
            check(r["impure"]["mode"] == "refuse" and r["impure"]["total"] == 8,
                  "refuse: counted (total %d)" % r["impure"]["total"])
        else:
            check(r["texts"] == ["BEFORE 2", "AFTER 2 402", "LABEL G2"] and r["groups"] == ["G2"]
                  and target and target[-1][3] == 2,
                  "off: the calls go ahead: %s, TARGET's events %s" % (r["texts"], target))
            check(lines == [] and r["impure"]["mode"] == "off" and r["impure"]["total"] == 0
                  and r["impure"]["paints"] == 0,
                  "off: nothing logged or counted")
        check(r["pureTexts"] == ["PURE 0"], "%s: PURE paints as ever" % name)


def test_midi_per_source(an, work):
    print("-- MIDI per source: the engine fixture in slots 10 and 11 (an-a, an-b)")
    if not build_jacktest():
        check(False, "build/jacktest could not be built")
        return
    a, b = 10, 11
    an.source_load(a, FIXTURE, jackname="an-a", timeout_ms=60000 * SLOW)
    an.source_load(b, FIXTURE, jackname="an-b", timeout_ms=60000 * SLOW)
    an.read_values()
    reader_a = JackTest("an-a", "%.1f:cc=1,99" % (1.5 * SLOW), seconds=4)
    reader_b = JackTest("an-b", seconds=4)
    time.sleep(0.8 * SLOW)
    an.set_value(a, 3, 61)
    an.set_value(b, 3, 71)
    events = collect_values(an, 3, lambda e: e[0] == a and e[1] == 1 and e[3] == 99)
    _, ev_a, _, err_a = reader_a.result()
    _, ev_b, _, err_b = reader_b.result()
    cc_a = [d for _, _, d in ev_a if len(d) == 3 and d[0] == 0xB0 and d[1] == 3]
    cc_b = [d for _, _, d in ev_b if len(d) == 3 and d[0] == 0xB0 and d[1] == 3]
    check(cc_a == [bytes([0xB0, 3, 61])] and cc_b == [bytes([0xB0, 3, 71])],
          "each source's output on its own client only: an-a %s, an-b %s %s%s"
          % (cc_a, cc_b, err_a[-200:], err_b[-200:]))
    into_a = [e for e in events if e[1] == 1 and e[3] == 99]
    check(into_a and all(e[0] == a and e[5] == z.ANTON_ORIGIN_MIDI for e in into_a),
          "CC 1 into an-a's Port 1 in: slot %d's RATE 99 (origin midi): %s" % (a, into_a))
    rate_b = next(c for c in an.page_view(b)["controls"] if c["id"] == 1)["values"][0]["value"]
    check(not any(e[0] == b and e[1] == 1 for e in events) and rate_b != 99,
          "and not slot %d's (its RATE %s)" % (b, rate_b))
    stats = an.stats()
    check(stats["midiIn"]["tagged"] > 0 and stats["midiIn"]["dropped"] == 0,
          "tagged input: %s" % stats["midiIn"])


def quarter_spacing(notes):
    times = [t for t, _ in notes]
    return [b - a for a, b in zip(times, times[1:])]


def test_transport(an, work):
    print("-- the shared JACK transport: two sources follow it; a third joins it rolling")
    a, b, c = 10, 11, 12
    bpm = 120.0
    beat = 60.0 / bpm
    stats0 = an.stats()["jack"]
    master = JackTest("an-a", "--master", bpm, "0.2:locate=0", "0.5:start", seconds=7)
    follower = JackTest("an-b", seconds=7)
    joiner = JackTest("an-c", seconds=7)
    time.sleep(3.0 * SLOW)
    t = time.time()
    an.source_load(c, FIXTURE, jackname="an-c", timeout_ms=60000 * SLOW)
    an.set_value(c, 3, 81)
    check(True, "slot %d loaded while rolling in %.2f s" % (c, time.time() - t))
    _, ev_a, acts, err = master.result()
    _, ev_b, _, _ = follower.result()
    _, ev_c, _, err_c = joiner.result()
    start = acts.get("start", 0)
    notes_a, notes_b, notes_c = notes_on(ev_a), notes_on(ev_b), notes_on(ev_c)
    check([n for _, n in notes_a].count(100) == 1 and [n for _, n in notes_b].count(100) == 1,
          "Start reached both (note 100 once each): %s / %s %s"
          % (notes_a[:3], notes_b[:3], err[-200:]))
    quarters_a = [(t, n) for t, n in notes_a if n in (61, 73)]
    quarters_b = [(t, n) for t, n in notes_b if n in (71, 83)]
    check(len(quarters_a) >= 8 and len(quarters_b) >= 8
          and not any(n in (71, 83, 81, 93) for _, n in notes_a)
          and not any(n in (61, 73, 81, 93) for _, n in notes_b),
          "both play their quarter notes, each on its own client: %d / %d"
          % (len(quarters_a), len(quarters_b)))
    # the first beats of a roll come a period early on pipewire (its first
    # rolling cycles repeat position 0; tests/jack_test.py skips them too)
    spacing = quarter_spacing(quarters_a[2:]) + quarter_spacing(quarters_b[2:])
    check(spacing and all(abs(d - beat) < 0.01 * SLOW for d in spacing),
          "every quarter note %.3f s apart, a load meanwhile: %.4f .. %.4f" % (
              beat, min(spacing or [0]), max(spacing or [0])))
    pairs = [min(abs(ta - tb) for tb, _ in quarters_b) for ta, _ in quarters_a[1:-1]]
    check(pairs and max(pairs) < 0.01 * SLOW, "in phase with each other (%.4f s)"
          % max(pairs or [0]))
    check(102 in [n for _, n in notes_c] and 100 not in [n for _, n in notes_c],
          "the source loaded while rolling got Song Position and Continue (note 102): %s %s"
          % (notes_c[:4], err_c[-200:]))
    check(102 not in [n for _, n in notes_a] and 102 not in [n for _, n in notes_b]
          and [n for _, n in notes_a].count(100) == 1,
          "the others got neither (no 100 again, no 102): %s / %s"
          % ([(round(t, 3), n) for t, n in notes_a if n >= 100],
             [(round(t, 3), n) for t, n in notes_b if n >= 100]))
    quarters_c = [(t, n) for t, n in notes_c if n in (81, 93)]
    pairs = [min(abs(tc - ta) for ta, _ in quarters_a) for tc, _ in quarters_c]
    check(len(quarters_c) >= 3 and max(pairs or [1]) < 0.01 * SLOW,
          "and plays its quarter notes in phase with them (%d, %.4f s) %s"
          % (len(quarters_c), max(pairs or [0]), [round(p, 4) for p in pairs]))
    joined = [t for t, n in notes_c if n == 102]
    check(joined and quarters_c and quarters_c[0][0] >= joined[0] - 0.001,
          "nothing before its join: the shared clock waits for it (first quarter %.3f s, "
          "Continue %.3f s)" % (quarters_c[0][0] if quarters_c else 0, joined[0] if joined else 0))
    bars = [t for t, n in quarters_c if n == 93]
    bars_a = [t for t, n in quarters_a if n == 73]
    check(all(min(abs(t - u) for u in bars_a) < 0.01 * SLOW for t in bars),
          "its bars on the others' bars")
    stats = an.stats()["jack"]
    check(stats["joins"] - stats0["joins"] == 1 and stats["relocations"] == stats0["relocations"]
          and stats["following"], "one join, no relocation: %s" % stats)

    print("-- a timebase master whose tick stalls within the beat (stock zynseq)")
    stats0 = an.stats()["jack"]
    master = JackTest("an-a", "--master", bpm, "--stall", "0.2:locate=12345", "0.5:start",
                      seconds=5)
    time.sleep(0.2)
    _, ev_a, acts, err = master.result()
    notes_a = notes_on(ev_a)
    quarters_a = [(t, n) for t, n in notes_a if n in (61, 73)]
    spacing = quarter_spacing(quarters_a)
    check(len(quarters_a) >= 7 and all(abs(d - beat) < 0.02 * SLOW for d in spacing),
          "the clock keeps running: %d quarter notes %.3f s apart (%.4f .. %.4f) %s"
          % (len(quarters_a), beat, min(spacing or [0]), max(spacing or [0]), err[-200:]))
    stats = an.stats()["jack"]
    check(stats["stalls"] > stats0["stalls"] and stats["interpolatedCycles"]
          > stats0["interpolatedCycles"] and stats["relocations"] == stats0["relocations"],
          "interpolated from the frames, locked again at each beat, no relocation: stalls "
          "%d, cycles %d" % (stats["stalls"] - stats0["stalls"],
                             stats["interpolatedCycles"] - stats0["interpolatedCycles"]))
    for slot in (a, b, c):
        an.source_unload(slot, timeout_ms=30000 * SLOW)
    check(an.stats()["jack"]["clients"] == 0 and not an.stats()["jack"]["following"],
          "all three unloaded: no client, no follower")


def test_join_euclidean(an, work, preset):
    """L4 feedback: a source restored while the transport rolls joins it on
    the running source's grid and pattern step (Euclidean ignores Song
    Position, so the join is at a bar; STEP GRID continues from it), also
    when the roll began a fraction of a pulse into the bar (the first Clock
    after Start is the bar's)."""
    a, b = 13, 14
    bpm = 100.0
    sixteenth = 60.0 / bpm / 4
    an.source_load(a, preset["path"], jackname="an-ea", jack_out=z.ANTON_JACK_OUT_MERGE,
                   timeout_ms=60000 * SLOW)
    an.set_value(a, *preset["clock"])  # its clock source: MIDI Clock (Euclidean: on MIDI IO
    #                                  port 1, the clock port)
    an.set_value(a, preset["pulses"], 5)  # channel 1: 5 pulses in 16 steps (irregular)
    state = work / ("%s-join.json" % preset["stem"])
    an.state_get(a, str(state), timeout_ms=10000 * SLOW)
    for label, extra in (("a master 200 frames into the bar", []),
                         ("a master whose tick stalls (stock zynseq)", ["--stall"])):
        print("-- the join, %s in slots %d and %d at %g BPM: %s" % (preset["name"], a, b, bpm, label))
        stats0 = an.stats()["jack"]
        master = JackTest("an-ea", "--master", bpm, *extra, "0.2:locate=200", "0.5:start",
                          seconds=11)
        joiner = JackTest("an-eb", seconds=11)
        time.sleep(3.3 * SLOW)
        # as the engine adds a processor with a saved state: a load (its JACK
        # client), then the state (CLK SRC external from the start)
        an.source_load(b, preset["path"], jackname="an-eb", jack_out=z.ANTON_JACK_OUT_MERGE,
                       timeout_ms=60000 * SLOW)
        an.state_set(b, str(state), timeout_ms=60000 * SLOW)
        _, ev_a, acts, err_a = master.result()
        _, ev_b, _, err_b = joiner.result()
        # a script cut short by the watchdog plays nothing: said as such
        cuts = [text for _, _, text in an.read_log()[0] if "lua watchdog" in text]
        check(not cuts, "no Lua watchdog cut while the source loads and joins: %s" % cuts[:2])
        hits_a = [t for t, n in notes_on(ev_a) if n == 36]
        hits_b = [t for t, n in notes_on(ev_b) if n == 36]
        check(len(hits_a) >= 15 and len(hits_b) >= 5,
              "both play channel 1 (note 36): %d / %d hits %s%s"
              % (len(hits_a), len(hits_b), err_a[-200:], err_b[-200:]))
        if not hits_a or not hits_b:
            continue
        # the two readers end apart: the joined source's notes while the
        # running source's were still read
        hits_b = [t for t in hits_b if t <= hits_a[-1] + 0.003] or hits_b
        # the running source's pattern: 5 hits a bar, irregular
        # (once the joined source plays: its first note is at a bar; while the
        # firmware thread loads a preset the others' notes can come late,
        # under TSan by a sixteenth and more)
        grid = [(t - hits_b[0]) / sixteenth for t in hits_a if t >= hits_b[0] - 0.003]
        steps = sorted({round(g) % 16 for g in grid})
        # (a sanitizer build stalls longer while the firmware thread loads:
        # 7.6 ms seen under ASan before API 6 too, so the tolerance scales)
        check(len(steps) == 5 and all(abs(g - round(g)) * sixteenth < 0.003 * SLOW for g in grid),
              "the running source meanwhile: 5 hits in 16 steps %s, on the grid (off by %.1f ms "
              "at most)" % (steps, max([abs(g - round(g)) * sixteenth * 1000 for g in grid] or [0])))
        # (both sources' notes are Lua's: under a sanitizer one is late
        # by more, 6 ms seen under TSan, so the tolerance scales here too)
        near = 0.003 * SLOW
        offsets = [min((tb - ta for ta in hits_a), key=abs) * 1000 for tb in hits_b]
        check(max(abs(o) for o in offsets) <= near * 1000,
              "every note of the joined source on one of the running source's (+-%g ms): "
              "%.1f .. %.1f ms" % (near * 1000, min(offsets), max(offsets)))
        span = [ta for ta in hits_a if hits_b[0] - near <= ta <= hits_b[-1] + near]
        missing = [round((ta - hits_b[0]) / sixteenth) for ta in span
                   if min(abs(ta - tb) for tb in hits_b) > near]
        check(not missing and len(span) == len(hits_b),
              "the same pattern step: the running source's %d hits meanwhile all on the joined "
              "source's %d (steps missing %s)" % (len(span), len(hits_b), missing))
        stats = an.stats()["jack"]
        check(stats["joins"] > stats0["joins"] and stats["relocations"] == stats0["relocations"]
              and stats["starts"] == stats0["starts"] + 1,
              "Start once, joined, no relocation: %s" % stats)
        an.source_unload(b, timeout_ms=30000 * SLOW)
    an.source_unload(a, timeout_ms=30000 * SLOW)


def test_sysex_ignored(an, work):
    print("-- SysEx for the firmware itself into a source's Port 1 in: ignored")
    slot = 15
    an.source_load(slot, FIXTURE, jackname="an-sx", timeout_ms=60000 * SLOW)
    an.read_values()
    an.read_log()
    before = an.stats()["midiIn"]["sysexIgnored"]
    # reboot, update mode, Lua to run (08 0D "print('x')"), an upload's start
    # (01 01), then one more after the log's second; a CC to see it alive
    lua = "".join("%02X" % b for b in b"print('sysex ran')")
    sender = JackTest("an-sx", "0.3:sysex=F00021457F78F7", "0.4:sysex=F00021457F7FF7",
                      "0.5:sysex=F0002145080D%sF7" % lua, "0.6:sysex=F00021450101F7",
                      "1.8:sysex=F00021457F78F7", "2.2:cc=1,77", seconds=3)
    events = collect_values(an, 6, lambda e: e[0] == slot and e[1] == 1 and e[3] == 77)
    _, _, _, err = sender.result()
    log = []
    for _ in range(10):
        log += an.read_log()[0]
    check(an.alive(), "the runtime runs on after reboot and update-mode SysEx %s" % err[-200:])
    ignored = an.stats()["midiIn"]["sysexIgnored"] - before
    check(ignored == 5, "all five ignored (anton_stats midiIn.sysexIgnored %d)" % ignored)
    lines = [text for _, _, text in log if "Electra SysEx" in text]
    check(len(lines) == 2 and "reboot" in lines[0] and "slot %d" % slot in lines[0]
          and "Port 1 in ignored" in lines[0] and "3 more since the last line" in lines[1],
          "one log line a second at most: %s" % lines)
    check(not any("sysex ran" in text for _, _, text in log), "the Lua in one did not run")
    check(any(e[0] == slot and e[1] == 1 and e[3] == 77 for e in events),
          "a CC after them still reaches the source")
    an.source_unload(slot, timeout_ms=30000 * SLOW)


INPUTS = HERE / "fixtures" / "inputs" / "inputs.epr"


def value_of(an, slot, control):
    c = next(c for c in an.page_view(slot)["controls"] if c["id"] == control)
    return c["values"][0]["value"]


def test_knob_steps(an, work):
    """API 6: anton_turn_pot with ANTON_POT_KNOB_STEPS on a source off screen
    scales a turn as the unit's knob does on screen (a proportional fader,
    a discrete list), the steps banked until the knob's touch end."""
    print("-- knob steps off screen (ANTON_POT_KNOB_STEPS) as on screen: a fader and a list")
    slot = 30
    an.source_load(slot, INPUTS, timeout_ms=60000 * SLOW)
    turns = [("turn", 10), ("turn", 1), ("up",), ("turn", 1), ("fine", -9), ("turn", -2),
             ("up",), ("turn", 60), ("up",), ("turn", -40)]
    lturns = [("turn", 7), ("turn", 1), ("turn", 16), ("turn", 4), ("up",), ("turn", 4),
              ("fine", 63), ("fine", 1), ("turn", -8), ("turn", -30)]

    def run(pot, control, sequence, flags):
        # a pause after each change: on screen a list's knob steps from the
        # index its component shows, which the repaint pass brings up to
        # date (ListControl::stepIndex; the unit's too)
        an.set_value(slot, control, 0, "value")
        an.touch_pot(slot, pot, 0)
        time.sleep(0.1)
        seen = []
        for step in sequence:
            if step[0] == "up":
                an.touch_pot(slot, pot, 0)
                continue
            f = flags | (z.ANTON_POT_FINE if step[0] == "fine" else 0)
            an.turn_pot(slot, pot, step[1], f)
            time.sleep(0.1)
            seen.append(value_of(an, slot, control))
        return seen

    plain = run(1, 1, [("turn", 3), ("fine", 9)], 0)
    check(plain == [3, 4], "without the flag, off screen: a value step per delta (fine: per 8) "
          "as before: %s" % plain)
    off_fader = run(1, 1, turns, z.ANTON_POT_KNOB_STEPS)
    off_list = run(2, 2, lturns, z.ANTON_POT_KNOB_STEPS)
    check(off_fader[:3] == [23, 26, 28],
          "the fader (0-127) off screen: 10 knob steps 23 values (2.38 a step: 23.8, the rest "
          "banked), 1 more 3 (0.8 + 2.4), after a touch end 2 (the rest forgotten): %s"
          % off_fader)
    check(off_list[:6] == [0, 1, 3, 3, 3, 4],
          "the list (5 items) off screen: an item per 8 knob steps (45 degrees): 7 nothing, "
          "1 more an item, 16 two, 4 nothing, after a touch end 4 more nothing, then 63 fine "
          "an item: %s" % off_list)
    an.source_foreground(slot)
    on_fader = run(1, 1, turns, 0)
    on_list = run(2, 2, lturns, 0)
    on_fader_flag = run(1, 1, turns, z.ANTON_POT_KNOB_STEPS)
    an.source_foreground(-1)
    check(off_fader == on_fader and off_list == on_list,
          "off screen with ANTON_POT_KNOB_STEPS exactly as on screen (the unit's knob): fader %s, "
          "list %s" % (on_fader, on_list))
    check(on_fader_flag == on_fader, "on screen the flag changes nothing")
    ok, _ = expect_error(z.ANTON_EINVAL, an.turn_pot, slot, 1, 1, 8)
    check(ok, "an unknown flag: EINVAL")
    an.source_unload(slot, timeout_ms=30000 * SLOW)


def test_load_block(an, work, grid):
    """The firmware thread's stalls while a preset loads (anton_stats firmware
    longestStallMs, lastLoadBlockMs)."""
    print("-- the firmware thread's longest stall during a load (%s)" % grid["name"])
    before = an.stats()["firmware"]
    slot = 33
    an.source_load(slot, grid["path"], timeout_ms=60000 * SLOW)
    after = an.stats()["firmware"]
    check(after["loadsMeasured"] == before["loadsMeasured"] + 1
          and 0 < after["lastLoadBlockMs"] <= after["longestStallMs"]
          and after["longestLoadBlockMs"] >= after["lastLoadBlockMs"],
          "%s's load: the longest stall %.1f ms (the runtime's longest %.1f ms, the "
          "longest of %d loads, unloads and restores %.1f ms)"
          % (grid["name"], after["lastLoadBlockMs"], after["longestStallMs"], after["loadsMeasured"],
             after["longestLoadBlockMs"]))
    an.source_unload(slot, timeout_ms=30000 * SLOW)
    check(an.stats()["firmware"]["loadsMeasured"] == before["loadsMeasured"] + 2,
          "the unload measured too")


def test_inputs_per_source(an, work):
    """SysEx and held notes per source: what comes in on a source's client
    reaches its context alone (midi.onSysex, schedule.whenNotes), a long
    SysEx split over several JACK events too."""
    print("-- SysEx and held notes per source: the inputs fixture in slots 31 (an-in-a) and "
          "32 (an-in-b)")
    a, b = 31, 32
    an.source_load(a, INPUTS, jackname="an-in-a", timeout_ms=60000 * SLOW)
    an.source_load(b, INPUTS, jackname="an-in-b", timeout_ms=60000 * SLOW)
    an.read_values()
    before = an.stats()["midiIn"]
    into_a = JackTest("an-in-a", "0.4:sysex=F07D0102030405F7", "0.7:longsysex=1000,100",
                      "1.2:on=60", "1.3:on=64", "2.2:on=67", "2.6:off=64", "2.7:off=60",
                      "2.8:off=67", seconds=3.2)
    into_b = JackTest("an-in-b", "0.5:sysex=F07D11F7", "1.7:on=67", "1.9:off=67", seconds=3.2)
    events = collect_values(an, 4.5 * SLOW)
    _, _, _, err_a = into_a.result()
    _, _, _, err_b = into_b.result()

    def series(slot, control):
        return [(round(e[3])) for e in events if e[0] == slot and e[1] == control]

    long_sum = (0x7D + sum(k % 128 for k in range(2, 999))) % 128
    check(series(a, 3)[-1:] == [2] and series(a, 4)[-1:] == [1000 % 128]
          and series(a, 5)[-1:] == [long_sum],
          "slot %d's midi.onSysex heard its two messages, the last 1000 bytes in 10 JACK "
          "events assembled whole (length %% 128 %d, sum %d): SYSEX %s LENGTH %s SUM %s %s"
          % (a, 1000 % 128, long_sum, series(a, 3), series(a, 4), series(a, 5), err_a[-200:]))
    check(series(b, 3) == [1] and series(b, 4) == [4] and series(b, 5) == [(0x7D + 0x11) % 128],
          "slot %d heard only its own (F0 7D 11 F7): SYSEX %s LENGTH %s SUM %s %s"
          % (b, series(b, 3), series(b, 4), series(b, 5), err_b[-200:]))
    after = an.stats()["midiIn"]
    check(after["sysex"] - before["sysex"] == 3 and after["sysexDropped"] == before["sysexDropped"],
          "anton_stats midiIn: 3 SysEx taken, none dropped: %s" % after)
    chord_a, chord_b = series(a, 6), series(b, 6)
    check(chord_b == [],
          "slot %d's whenNotes(C E G): G held on its input while C and E were held on slot "
          "%d's does not fire it (the held notes are each context's): %s" % (b, a, chord_b))
    check(chord_a == [1, 0],
          "slot %d's fires once G joins C and E on its own input, and releases: %s"
          % (a, chord_a))
    an.source_unload(a, timeout_ms=30000 * SLOW)
    an.source_unload(b, timeout_ms=30000 * SLOW)


TEXT = HERE / "fixtures" / "widgets" / "text.epr"


def test_text_beyond_ascii(an, work):
    """A widget's text beyond ASCII: each such byte laid out as the unit
    lays it out (the space's glyph: no ink, a space's advance), so its print
    op has the pens of the same text with a space for each of them
    (tests/widget_test.py replays both and compares the pictures)."""
    print("-- text beyond ASCII in a widget: laid out as the unit does (a space per byte)")
    slot = 35
    an.source_load(slot, TEXT, timeout_ms=60000 * SLOW)
    an.request_paint(slot, 1, timeout_ms=10000 * SLOW)
    an.request_paint(slot, 2, timeout_ms=10000 * SLOW)
    utf8 = [op.fields for op in frame_of(an, slot, 1)[0].ops if op.name == "text"]
    ascii = [op.fields for op in frame_of(an, slot, 2)[0].ops if op.name == "text"]
    check([f["text"] for f in utf8] == ["A\u00e9\u20acB", "x\x7fy\x01z", "\u00dcBER"]
          and [f["text"] for f in ascii] == ["A     B", "x y z", "  BER"],
          "the scripts' strings, as given: %s / %s" % ([f["text"] for f in utf8],
                                                       [f["text"] for f in ascii]))
    same = all(u["pens"] == a["pens"] and u["textWidth"] == a["textWidth"] and u["x"] == a["x"]
               for u, a in zip(utf8, ascii)) and len(utf8) == len(ascii) == 3
    check(same, "every byte beyond 0x20-0x7E advanced the pen by a space, left, centred and "
          "right aligned alike: pens %s" % [f["pens"] for f in utf8][:1])
    an.source_unload(slot, timeout_ms=30000 * SLOW)


def tempo_map_beats(frame, rate, bpm, change_frame, change_bpm):
    if frame < change_frame:
        return frame / rate * bpm / 60.0
    return change_frame / rate * bpm / 60.0 + (frame - change_frame) / rate * change_bpm / 60.0


def test_tempo_change_phase(an, work):
    """The phase at a roll's start under a stalled tick after a tempo change:
    from the master's JackBBTFrameOffset when it gives one."""
    print("-- a roll mid-beat after a tempo change, the tick stalled: the phase from "
          "JackBBTFrameOffset")
    slot = 34
    an.source_load(slot, FIXTURE, jackname="an-tempo", timeout_ms=60000 * SLOW)
    an.set_value(slot, 3, 61)
    change, bpm, later = 48000, 100.0, 150.0
    results = {}
    for offset in (True, False):
        stats0 = an.stats()["jack"]
        args = ["--master", bpm, "--stall", "--tempo-change", "%d:%g" % (change, later)]
        if offset:
            args.append("--bbt-offset")
        # 300000 frames: well after the change, part way into a beat
        master = JackTest("an-tempo", *(args + ["0.2:locate=300000", "0.6:start"]), seconds=5)
        master.result()
        rate = master.rate
        stats = an.stats()["jack"]
        quarters = [(tf, d[1]) for tf, d in master.transport_events
                    if len(d) == 3 and d[0] == 0x90 and d[1] in (61, 73) and d[2] > 0]
        beats = [(tempo_map_beats(tf, rate, bpm, change, later), n) for tf, n in quarters]
        # the notes come a constant latency after their clock: their phase in the beat
        phases = [b - math.floor(b) for b, _ in beats[2:]]
        latency = sorted(phases)[len(phases) // 2] if phases else 0
        spread = max(min(abs(p - latency), 1 - abs(p - latency)) for p in phases) if phases else 1
        bars = [b for b, n in beats[2:] if n == 73]
        bars_ok = bool(bars) and all(round(b - latency) % 4 == 0 for b in bars)
        relocations = stats["relocations"] - stats0["relocations"]
        results[offset] = (len(quarters), spread * 60.0 / later, bars_ok, relocations)
    n, spread, bars_ok, relocations = results[True]
    check(n >= 8 and spread < 0.003 * SLOW and bars_ok and relocations == 0,
          "with bbt_offset: %d quarter notes on the master's beats after the change (within "
          "%.4f s), the bar notes on its bars, no relocation" % (n, spread))
    n, spread, bars_ok, relocations = results[False]
    check(True, "without it (a constant tempo since frame 0 assumed, wrong after the change): "
          "within %.4f s, bars %s, %d relocation(s) (for comparison)"
          % (spread, "aligned" if bars_ok else "off", relocations))
    an.source_unload(slot, timeout_ms=30000 * SLOW)


def test_log_levels(an, work, grids):
    print("-- log levels: a step grid's load's routine lines are debug; Lua's print is Lua's; "
          "a Lua error is an error")
    for grid in grids:
        grid_log_levels(an, grid)
    bad = work / "bad.lua"
    bad.write_text("print('fixture print')\n"
                   "function preset.onReady()\n  error('fixture error')\nend\n")
    an.read_log()
    an.source_load(17, FIXTURE, lua=str(bad), timeout_ms=60000 * SLOW)
    time.sleep(0.5)
    log = []
    for _ in range(10):
        log += an.read_log()[0]
    printed = [level for level, _, text in log if "fixture print" in text]
    failed = [level for level, _, text in log if "fixture error" in text]
    check(printed and all(level == z.ANTON_LOG_LUA for level in printed)
          and z.LOG_SEVERITY[z.ANTON_LOG_LUA] == z.logging.DEBUG,
          "print(): ANTON_LOG_LUA (debug) %s" % printed)
    check(failed and all(level == z.ANTON_LOG_ERROR for level in failed),
          "the Lua error: ANTON_LOG_ERROR %s" % [t for _, _, t in log if "fixture error" in t])
    an.source_unload(17, timeout_ms=30000 * SLOW)


def grid_log_levels(an, grid):
    """A step grid's load: no errors, its control probes at debug, no
    info/host lines"""
    import threading
    name = grid["name"]
    lines, stop = [], []

    def drain():
        while not stop:
            lines.extend(an.read_log()[0])
            time.sleep(0.002)
        lines.extend(an.read_log()[0])
    an.read_log()
    reader = threading.Thread(target=drain)
    reader.start()
    an.source_load(16, grid["path"], timeout_ms=60000 * SLOW)
    time.sleep(1)
    stop.append(True)
    reader.join()
    levels = {}
    for level, _, _ in lines:
        levels[level] = levels.get(level, 0) + 1
    probes = [level for level, _, text in lines if "getControl: control does not exist" in text]
    check(levels.get(z.ANTON_LOG_ERROR, 0) == 0 and probes
          and all(level == z.ANTON_LOG_DEBUG for level in probes)
          and levels.get(z.ANTON_LOG_DEBUG, 0) >= 100,
          "%s's load: no error lines, %d debug (its %d control probes): %s%s"
          % (name, levels.get(z.ANTON_LOG_DEBUG, 0), len(probes), levels,
             [text for level, _, text in lines if level <= z.ANTON_LOG_WARNING][:4]))
    routine = [(level, text) for level, _, text in lines
               if level in (z.ANTON_LOG_INFO, z.ANTON_LOG_HOST)]
    check(not routine, "%s's load: no info/host lines (routine output is debug): %s"
          % (name, routine[:5]))
    an.source_unload(16, timeout_ms=30000 * SLOW)


def test_dead(lib, work):
    print("-- a dead runtime (a reboot SysEx let through, test only): the rings, the log, "
          "anton_destroy closing the JACK clients")
    status, out, err = child(lib, "dead", [work, FIXTURE],
                             env={"ANTON_TEST_SYSEX_THROUGH": "1"})
    path = work / "child-dead.json"
    if not check(status == 0 and path.exists(), "the child ran (exit %d) %s" % (status, err[-1500:])):
        return
    r = json.loads(path.read_text())
    check(r["aliveBefore"] and not r["aliveAfter"] and r["aliveCall"] == 0,
          "anton_alive: 1, then 0 after the reboot SysEx")
    for name in ("values", "view", "lanes"):
        check(r[name][1] == z.ANTON_EDEAD, "anton_read_%s: %d left, then EDEAD (%s)"
              % (name, r[name][0], r[name][1]))
    check(any("reset" in text and "ANTON_EDEAD" in text for _, _, text in r["log"]),
          "anton_read_log still reads, the cause in it")
    check(r["stats"] == z.ANTON_EDEAD and r["call"] == z.ANTON_EDEAD, "the calls: EDEAD")
    before = r["portsBefore"]
    check(before and len(before[0]) == 16 and len(before[1]) == 10,
          "two clients' ports before: %s" % (before,))
    check(r["portsAfter"] == [[], []], "anton_destroy of the dead runtime closed both clients "
          "(in %.2f s): %s" % (r["destroySeconds"], r["portsAfter"]))


def test_power_commands(lib, work):
    print("-- a preset's power commands (commands.run reboot, sleep): refused; a reset in "
          "the middle of a load answers ANTON_EDEAD at once")
    for allowed in ("0", "1"):
        status, out, err = child(lib, "power", [work, allowed],
                                 env={"ANTON_TEST_POWER_COMMANDS": allowed})
        path = work / ("child-power-%s.json" % allowed)
        if not check(status == 0 and path.exists(), "the child ran (exit %d) %s"
                     % (status, err[-1500:])):
            continue
        r = json.loads(path.read_text())
        texts = [text for _, _, text in r["log"]]
        if allowed == "0":
            check(r["load"] == 0 and r["alive"] == 1
                  and sum("refused" in t for t in texts if "reboot" in t or "sleep" in t) == 2
                  and any("power: still here" in t for t in texts),
                  "refused: the preset loads, its script goes on, the runtime lives (%s, %s)"
                  % (r["load"], [t for t in texts if "refused" in t]))
        else:
            check(r["load"] == z.ANTON_EDEAD and r["alive"] == 0 and r["seconds"] < 10,
                  "allowed (test only): the load answers EDEAD in %.1f s (%s)"
                  % (r["seconds"], r["load"]))


def test_no_python(lib, work, jack):
    print("-- no python3: loads and state round trips in-process, no child process")
    child_work = work / "nopython"
    poison = child_work / "poison"
    poison.mkdir(parents=True, exist_ok=True)
    marker = child_work / "python-ran"
    for name in ("python3", "python"):
        path = poison / name
        path.write_text("#!/bin/sh\necho \"$0 $*\" >> '%s'\nexit 99\n" % marker)
        path.chmod(0o755)
    (child_work / "not-a-preset.epr").write_text("{ this is not json")
    # our fixtures (.epr and .lua; the Mini fixture a project, .eproj),
    # and the community projects with data/
    presets = [(p["name"], str(p["path"])) for p in lfo_presets() + grid_presets()]
    presets += [(name, str(path)) for name, path in (("engine fixture", FIXTURE),
                                                     ("Mini fixture", MINI)) if path.exists()]
    env = {"PATH": "%s:%s" % (poison, os.environ.get("PATH", ""))}
    status, out, err = child(lib, "nopython", [child_work, "1" if jack else "0",
                                               json.dumps(presets)], env=env)
    check(status == 0 and out == "" and err == "", "the child ran (exit %d) %s" % (status, err[-1500:]))
    if status != 0:
        return
    result = json.loads((child_work / "child-nopython.json").read_text())
    check(not marker.exists(), "python3 never ran (the poisoned one on PATH): %s"
          % (marker.read_text() if marker.exists() else ""))
    check(result["children"] == 0, "no child process made during the loads and restores "
          "(SIGCHLD %d times)" % result["children"])
    for name, _ in presets:
        first, second = result["states"][name]
        load, restore = result["seconds"][name]
        check(len(first["presets"]) == 1, "%s: loaded in %.2f s, its state: one preset"
              % (name, load))
        same_state(first, second, "%s round trip (no python3, restored in %.2f s)"
                   % (name, restore))
    check(result["refused"] and "not valid JSON" in result["refused"]
          and "not-a-preset" in result["refused"],
          "a broken preset refused in-process: %s" % result["refused"])
    log = result["log"]
    check(any(line.startswith("host: preset load failed: load: ") and "not-a-preset" in line
              for line in log), "and the reason in the log: %s"
          % [line for line in log if "failed" in line][:2])
    check(any(line.startswith("host: load: ") and " -> " in line for line in log)
          and any(line.startswith("host: state set: ") and "staged" in line for line in log),
          "the loads and restores in the log (debug)")


PORTMAP = HERE / "fixtures" / "portmap" / "portmap.epr"
ACID = DATA / "Acid Machine v0.9.3.1.eproj"
KEY_ZONES = DATA / "Key Zones.eproj"


def items_of(view, control):
    """[(value, label)] of a list control's items in a page view"""
    for c in view["controls"]:
        if c["id"] == control:
            return [(i["value"], i["label"]) for i in c["values"][0].get("items", [])]
    return None


def ports_of(an, slot):
    return next(s for s in an.stats()["sources"] if s["slot"] == slot)["ports"]


def routes_of(ports):
    return {k: v["to"] for k, v in ports["outputs"].items()}


def probe_ports(an, slot, value):
    """The fixture's PROBE: what midi.portName/portRoute say, {interface: [port 0, 1, 2]}"""
    an.read_log()
    an.set_value(slot, 5, value)
    lines = []
    wait_for(lambda: lines.extend(an.read_log()[0]) or sum("PORTS " in t for _, _, t in lines) >= 4, 3)
    out = {}
    for _, _, text in lines:
        if "PORTS " in text:
            words = text.split("PORTS ", 1)[1]
            interface, rest = words.split(" ", 1)
            out[interface] = [part.split("=", 1)[1] for part in rest.split("|") if "=" in part]
    return out


def test_port_map(an, work, jack):
    """API 10: the port map (docs/port-map-plan.md P1, P2) on the port map
    fixture (tests/fixtures/portmap): the default from its device's port,
    a map's routes (chain, port, null: dropped and counted), the USB HOST
    ports, labels (cut to 10 characters), the overlays in the unit's
    vocabulary relabelled (one that is not: kept), midi.portName and
    portRoute, a doubled map refused, the map across a state restore and a
    reload, back to the default."""
    print("-- the port map (API 10): the port map fixture in slot 40")
    if jack and not build_jacktest():
        check(False, "build/jacktest could not be built")
        return
    slot = 40
    name = "an-ports" if jack else None
    an.source_load(slot, PORTMAP, jackname=name, jack_out=z.ANTON_PORT_DIN1,
                   timeout_ms=60000 * SLOW)
    ports = ports_of(an, slot)
    check(not ports["given"] and routes_of(ports) == {
        "usbdev1": "port", "usbdev2": "port", "ctrl": "port", "midi1": "port", "midi2": "chain",
        "usbhost1": "port", "usbhost2": "port"},
          "the default map: its device's port 2 on jack_out's MIDI IO family, midi2 -> chain: %s"
          % routes_of(ports))
    if jack:
        listed = jack_ports("^%s:" % name)
        check(listed is not None and listed[0] == ["%s:%s" % (name, p) for p in (
            "midi_out", "Port 1 out", "Port 2 out", "CTRL out", "MIDI 1 out", "MIDI 2 out",
            "usbhost1", "usbhost2")] and listed[1] == ["%s:%s" % (name, p) for p in (
                "Port 1 in", "Port 2 in", "CTRL in", "MIDI 1 in", "MIDI 2 in")],
              "M3's ports in M3's order (midi_out and Port 1 in first), then usbhost1, usbhost2: "
              "%s" % (listed,))
        check(ports["outputs"]["usbhost1"]["jackPort"] == name + ":usbhost1"
              and ports["outputs"]["midi1"]["jackPort"] == name + ":MIDI 1 out",
              "stats name each output's JACK port: %s" % {
                  k: v["jackPort"] for k, v in ports["outputs"].items()})
    view = an.page_view(slot)
    check(items_of(view, 2) == [(0, "Port 1"), (1, "Port 2"), (2, "Off")]
          and items_of(view, 3)[0] == (0, "USB DEV 1"),
          "no labels given: the overlays as the preset has them: %s" % items_of(view, 2))
    probed = probe_ports(an, slot, 1)
    check(probed == {"MIDI_IO": ["MIDI IO 1/port", "MIDI IO 2/chain", "nil/nil"],
                     "USB_DEV": ["USB DEV 1/port", "USB DEV 2/port", "CTRL/port"],
                     "USB_HOST": ["USB HOST 1/port", "USB HOST 2/port", "nil/nil"],
                     "ALL": ["nil/nil", "nil/nil", "nil/nil"]},
          "midi.portName/portRoute without a map: the unit's names, the default's routes: %s"
          % probed)

    the_map = {"outputs": {
        "midi1": {"label": "HW Out 1", "to": "chain"},
        "midi2": {"label": "Ch 3 In and more", "to": "port"},
        "usbdev1": {"label": "USB Gadget", "to": "port"},
        "usbdev2": {"to": None},
        "usbhost1": {"label": "Pads"},
        "usbhost2": {"label": "Synth", "to": "port:usbhost2"},
        "ctrl": {"label": "Editor"}},
        "inputs": {"midi1": {"label": "Keys"}, "midi2": {"label": "Ä" * 12}}}
    readers = {}
    if jack:
        for port in ("midi_out", "usbhost1", "usbhost2", "Port 2 out", "MIDI 1 out"):
            readers[port] = JackTest(name, "--from", port, seconds=4)
        time.sleep(0.8 * SLOW)
    an.source_ports(slot, the_map)
    ports = ports_of(an, slot)
    labels = {k: v["label"] for k, v in ports["outputs"].items()}
    check(ports["given"] and routes_of(ports) == {
        "usbdev1": "port", "usbdev2": None, "ctrl": "port", "midi1": "chain", "midi2": "port",
        "usbhost1": "port", "usbhost2": "port"},
          "the map's routes in force: %s" % routes_of(ports))
    check(labels["midi2"] == "Ch 3 In an" and labels["midi1"] == "HW Out 1"
          and ports["inputs"]["midi2"]["label"] == "Ä" * 10
          and ports["inputs"]["midi1"]["label"] == "Keys" and labels["usbdev2"] is None,
          "labels per source, cut to 10 characters (UTF-8 whole): %s, inputs %s"
          % (labels, {k: v["label"] for k, v in ports["inputs"].items() if v["label"]}))
    view = an.page_view(slot)
    check(items_of(view, 2) == [(0, "HW Out 1"), (1, "Ch 3 In an"), (2, "Off")],
          "PORT ('Port 1', 'Port 2', 'Off'): port 1's output to the chain, port 2's MIDI IO "
          "(none of port 2 goes to the chain), 'Off' kept: %s" % items_of(view, 2))
    check(items_of(view, 3) == [(0, "USB Gadget"), (1, "Ch 3 In an"), (2, "Editor"), (3, "Pads"),
                                (4, "ALL PORT 1"), (5, "OFF")],
          "DEST ('USB DEV 1', 'midi io 2', 'CTRL', 'USB HOST 1', 'ALL PORT 1', 'OFF'): "
          "relabelled, 'ALL PORT 1' and 'OFF' kept: %s" % items_of(view, 3))
    check(items_of(view, 4) == [(0, "Port 1"), (1, "Legato")],
          "MIXED ('Port 1', 'Legato'): not the unit's vocabulary, kept: %s" % items_of(view, 4))
    an.read_values()
    an.set_value(slot, 2, 1)
    events = collect_values(an, 2, lambda e: e[0] == slot and e[1] == 2)
    text = [e[6] for e in events if e[0] == slot and e[1] == 2]
    check(text[-1:] == ["Ch 3 In an"] and [e[3] for e in events if e[1] == 2][-1:] == [1],
          "a PORT change: its value 1, its text the label: %s" % text)
    probed = probe_ports(an, slot, 2)
    check(probed == {"MIDI_IO": ["HW Out 1/chain", "Ch 3 In an/port", "nil/nil"],
                     "USB_DEV": ["USB Gadget/port", "USB DEV 2/nil", "Editor/port"],
                     "USB_HOST": ["Pads/port", "Synth/port", "nil/nil"],
                     "ALL": ["nil/nil", "nil/nil", "nil/nil"]},
          "midi.portName/portRoute: the labels (the unit's name without one), the routes: %s"
          % probed)
    dropped = ports["dropped"]
    an.set_value(slot, 6, 99)  # SENDS: CC 20-25 on each output by name
    an.set_value(slot, 1, 50)  # its device's CC 7: port 2 of every interface
    time.sleep(0.3)
    ports = ports_of(an, slot)
    check(ports["dropped"] == dropped + 2,
          "usbdev2 -> null: its CC 24 and CC 7 dropped, counted (%d -> %d)"
          % (dropped, ports["dropped"]))
    if jack:
        got = {}
        for port, reader in readers.items():
            _, events, _, err = reader.result()
            got[port] = [(d[1], d[2]) for _, _, d in events if len(d) == 3 and d[0] == 0xB0]
        check(got["midi_out"] == [(20, 99)],
              "midi_out: only midi1's CC 20 (the one output to the chain): %s" % got["midi_out"])
        check(got["MIDI 1 out"] == [(20, 99)] and got["usbhost1"] == [(22, 99)]
              and sorted(got["usbhost2"]) == [(7, 50), (25, 99)],
              "the outputs' own ports: MIDI 1 out %s, usbhost1 %s, usbhost2 %s (the USB HOST "
              "ports carry what goes to USB_HOST, nothing plugged in)"
              % (got["MIDI 1 out"], got["usbhost1"], got["usbhost2"]))
        check(got["Port 2 out"] == [], "Port 2 out (usbdev2 -> null): nothing: %s"
              % got["Port 2 out"])

    if jack:
        # a long SysEx into USB DEV 1 in: the router's thru (USB DEV to USB
        # HOST) hands it on in the USB driver's 128-byte pieces, which the
        # USB HOST port's device takes whole (pieces not in threes)
        reader = JackTest(name, "--from", "usbhost1", "0.8:longsysex=300,50", seconds=2.5)
        _, events, _, err = reader.result()
        expected = (0xF0 + 0x7D + sum(k % 128 for k in range(2, 299)) + 0xF7)
        check(reader.sizes == [(300, expected)],
              "a 300-byte SysEx into Port 1 in reaches usbhost1 whole (the router's thru): %s "
              "(expected [(300, %d)]) %s" % (reader.sizes, expected, err[-200:]))

    # refused maps: the map in force unchanged
    an.read_log()
    ok, text = expect_error(z.ANTON_EREFUSED, an.source_ports, slot,
                            {"outputs": {"midi2": {"to": "chain"}, "usbhost2": {"to": "chain"}}})
    log = [t for level, _, t in an.read_log()[0] if "port map is refused" in t]
    check(ok and "merge" in text and log,
          "midi2 and usbhost2 both to the chain without merge: EREFUSED, the reason (%s), a "
          "log line (%s)" % (text, log[:1]))
    for bad, why in (('{"outputs": {"midi3": {}}}', "an unknown output"),
                     ('{"outputs": {"midi1": {"to": "elsewhere"}}}', "an unknown \"to\""),
                     ('{"outputs": [', "not JSON"), ('{"output": {}}', "an unknown key"),
                     ('{"merge": 1}', "merge not a boolean")):
        ok, text = expect_error(z.ANTON_EINVAL, an.source_ports, slot, bad)
        check(ok, "%s: EINVAL (%s)" % (why, text))
    check(routes_of(ports_of(an, slot))["midi1"] == "chain"
          and items_of(an.page_view(slot), 2)[0] == (0, "HW Out 1"),
          "after the refusals the map in force is the one before")
    an.source_ports(slot, {"outputs": {"midi2": {"to": "chain"}, "usbdev2": {"to": "chain"}},
                           "merge": True})
    check(routes_of(ports_of(an, slot))["usbdev2"] == "chain" and ports_of(an, slot)["merge"],
          "the same with \"merge\": true: accepted")
    check(items_of(an.page_view(slot), 2) == [(0, "Port 1"), (1, "Port 2"), (2, "Off")],
          "a map without labels: the overlays' own labels back")

    # the map is the host's: across a state restore and a reload of the slot
    an.source_ports(slot, the_map)
    saved = work / "portmap-state.json"
    an.state_get(slot, saved)
    check("HW Out 1" not in saved.read_text() and "usbhost1" not in saved.read_text(),
          "not in the electra-state")
    an.state_set(slot, saved, timeout_ms=60000 * SLOW)
    check(ports_of(an, slot)["outputs"]["midi1"] == dict(
        ports_of(an, slot)["outputs"]["midi1"], to="chain", label="HW Out 1")
          and items_of(an.page_view(slot), 2)[0] == (0, "HW Out 1"),
          "kept across anton_state_set: %s, PORT %s" % (
              ports_of(an, slot)["outputs"]["midi1"], items_of(an.page_view(slot), 2)))
    an.source_load(slot, PORTMAP, jackname=name, jack_out=z.ANTON_PORT_DIN1,
                   timeout_ms=60000 * SLOW)
    check(ports_of(an, slot)["given"] and routes_of(ports_of(an, slot))["usbdev2"] is None
          and items_of(an.page_view(slot), 3)[0] == (0, "USB Gadget"),
          "kept across a reload of the slot: DEST %s" % items_of(an.page_view(slot), 3))
    an.source_ports(slot, None)
    ports = ports_of(an, slot)
    check(not ports["given"] and routes_of(ports)["midi2"] == "chain"
          and routes_of(ports)["usbdev2"] == "port"
          and items_of(an.page_view(slot), 2)[0] == (0, "Port 1"),
          "None: back to the default: %s" % routes_of(ports))
    an.source_unload(slot, timeout_ms=30000 * SLOW)
    ok, text = expect_error(z.ANTON_ENOSOURCE, an.source_ports, slot, None)
    check(ok, "no source: ENOSOURCE (%s)" % text)


def test_port_map_presets(an, work, jack):
    """The port map with the owner's presets (data/): Acid Machine's
    default from its device's port 2 and its PORT list (overlay 10, "Port
    1"/"Port 2") relabelled; Key Zones (a router preset addressing the
    interfaces one by one) with zone 1 on USB DEV 1 mapped to the chain
    ("merge": true): its PANIC's messages on midi_out."""
    print("-- the port map with Acid Machine and Key Zones")
    slot = 41
    if ACID.exists():
        an.source_load(slot, ACID, jackname="an-acid" if jack else None,
                       jack_out=z.ANTON_PORT_DIN1, timeout_ms=60000 * SLOW)
        ports = ports_of(an, slot)
        check(not ports["given"] and routes_of(ports)["midi2"] == "chain"
              and routes_of(ports)["midi1"] == "port",
              "Acid Machine: its device on port 2, jack_out MIDI IO: midi2 -> chain by default: "
              "%s" % routes_of(ports))
        check(items_of(an.page_view(slot, 3), 113) == [(0, "Port 1"), (1, "Port 2")],
              "its PORT list as the preset has it: %s" % items_of(an.page_view(slot, 3), 113))
        an.source_ports(slot, {"outputs": {"midi2": {"label": "Bass", "to": "chain"},
                                           "midi1": {"label": "HW Out 1", "to": "port"}}})
        check(items_of(an.page_view(slot, 3), 113) == [(0, "HW Out 1"), (1, "Bass")],
              "its PORT list (overlay 10) with the map's labels in the page view: %s"
              % items_of(an.page_view(slot, 3), 113))
        an.source_unload(slot, timeout_ms=30000 * SLOW)
    if KEY_ZONES.exists() and jack:
        # Key Zones addresses the interfaces one by one: its zones' notes go
        # through the mk2's router (routerLua, not in this firmware), but its
        # PANIC sends CC 123 and 120 on every channel of each live zone's
        # destination from its own Lua, zone 1's being USB DEV 1
        name = "an-zones"
        an.source_load(slot, KEY_ZONES, jackname=name, jack_out=z.ANTON_PORT_DIN1,
                       timeout_ms=60000 * SLOW)
        check(routes_of(ports_of(an, slot))["midi1"] == "chain",
              "Key Zones: its device on port 1: midi1 -> chain by default")
        panic = next(c for p in an.pages(slot)["pages"]
                     for c in an.page_view(slot, p["id"])["controls"] if c["name"] == "PANIC")

        def panic_heard():
            readers = {port: JackTest(name, "--from", port, seconds=2.5)
                       for port in ("midi_out", "Port 1 out")}
            time.sleep(0.8 * SLOW)
            an.set_value(slot, panic["id"], 0)
            an.set_value(slot, panic["id"], 1)
            heard = {}
            for port, reader in readers.items():
                _, events, _, _ = reader.result()
                heard[port] = [d for _, _, d in events if len(d) == 3 and d[0] & 0xF0 == 0xB0]
            return heard
        heard = panic_heard()
        check(len(heard["Port 1 out"]) == 32 and heard["midi_out"] == [],
              "by default zone 1's PANIC on USB DEV 1 reaches Port 1 out (%d CCs), not midi_out "
              "(%d)" % (len(heard["Port 1 out"]), len(heard["midi_out"])))
        an.source_ports(slot, {"outputs": {"midi1": {"label": "Chain", "to": "chain"},
                                           "usbdev1": {"label": "Chain", "to": "chain"}},
                               "merge": True})
        heard = panic_heard()
        check(len(heard["midi_out"]) == 32 and heard["midi_out"][:2] == [
            bytes([0xB0, 123, 0]), bytes([0xB0, 120, 0])],
              "usbdev1 -> chain (merge): zone 1's messages on USB DEV 1 reach midi_out: %d CCs "
              "%s" % (len(heard["midi_out"]), [d.hex() for d in heard["midi_out"][:2]]))
        an.source_unload(slot, timeout_ms=30000 * SLOW)

def main():
    global SLOW
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lib", default=os.environ.get("ANTON_LIB",
                                                        str(REPO / "build" / "libanton.so")))
    parser.add_argument("--jack", action="store_true", help="a JACK client for the source")
    parser.add_argument("--keep", action="store_true", help="keep the work directory")
    parser.add_argument("--child", nargs="+", help=argparse.SUPPRESS)
    args = parser.parse_args()
    lib = Path(args.lib).resolve()
    preload_sanitizer(lib)
    SLOW = 4 if needed_sanitizer(lib) else 1
    if args.child:
        return run_child(lib, args.child[0], args.child[1:])

    work = Path(tempfile.mkdtemp(prefix="anton-test-"))
    print("library %s, work %s" % (lib, work), flush=True)
    an = z.anton(str(lib))
    print("version %s" % an.version())
    check(an.libanton.anton_api_version() == z.ANTON_API_VERSION, "api version %d" % z.ANTON_API_VERSION)
    check(an.libanton.anton_abi_version() == z.ANTON_ABI_VERSION, "abi version %d" % z.ANTON_ABI_VERSION)
    t = time.time()
    # the Lua watchdog's budget is wall-clock time: under a sanitizer a script
    # runs 5-15 times slower, and Euclidean's onReady (about 40 ms plain) ran
    # past 250 ms under TSan, cut short as a Lua error, the preset left
    # without its clock handling (the join's "0 hits" under TSan)
    an.create(str(work / "instance"), transport=z.ANTON_TRANSPORT_JACK if args.jack
              else z.ANTON_TRANSPORT_INTERNAL, timeout_ms=120000,
              lua_watchdog_ms=watchdog_ms())
    check((work / "instance" / "card").is_dir(), "created in %.2f s: the card in the instance "
          "directory" % (time.time() - t))
    test_errors(an)
    if MINI.exists():
        test_mini(an, work)
    if GROUPS.exists():
        test_groups(an, work)
    if PAGESWITCH.exists():
        test_page_switches(an, work)
    test_empty_inputs(an, work)
    test_view_pages(an, work)
    test_view_push(an, work)
    if DETAIL.exists():
        test_detail_pages(an, work)
    if WATCHDOG.exists():
        test_lua_watchdog(an, work)
    if not have_community():
        # our fixtures stand in for them below (LANE LFO, STEP GRID)
        print("SKIP Send LFO and Euclidean 1.2 beside our fixtures, Euclidean's own groups and "
              "impure-call count: no %s (set ANTON_DATA)" % DATA)
    for lfo, grid in zip(lfo_presets(), grid_presets()):
        test_send_lfo(an, work, lib, args.jack, lfo)
        test_euclidean(an, work, lib, grid, lfo)
        print("-- unload")
        an.source_unload(0, timeout_ms=30000 * SLOW)
        ok, text = expect_error(z.ANTON_ENOSOURCE, an.page_view, 0)
        check(ok, "unloaded: ENOSOURCE (%s)" % text)
        check(not (work / "instance" / "card" / "ctrlv2" / "p000.epr").exists(),
              "its files left the card")
        if args.jack:
            ports = jack_ports("^anton-test:")
            check(ports == ([], []), "its JACK client is gone: %s" % (ports,))
        test_two_sources(an, work, args.jack, lfo, grid)
    if args.jack and FIXTURE.exists():
        test_midi_per_source(an, work)
        test_transport(an, work)
        for grid in grid_presets():
            test_join_euclidean(an, work, grid)
        test_sysex_ignored(an, work)
        if INPUTS.exists():
            test_inputs_per_source(an, work)
        test_tempo_change_phase(an, work)
    if INPUTS.exists():
        test_knob_steps(an, work)
    for grid in grid_presets():
        test_load_block(an, work, grid)
    if WIDGETS.exists():
        test_widgets(an, work, grid_presets())
        test_text_beyond_ascii(an, work)
        test_purity(an, work, lib, grid_presets())
    if FIXTURE.exists():
        test_log_levels(an, work, grid_presets())
    if PORTMAP.exists():
        test_port_map(an, work, args.jack)
    if ACID.exists() or KEY_ZONES.exists():
        test_port_map_presets(an, work, args.jack)
    test_no_python(lib, work, args.jack)
    test_power_commands(lib, work)
    if args.jack and FIXTURE.exists():
        test_dead(lib, work)
    print("-- a process ending without anton_destroy")
    status, out, err = child(lib, "noexit", [work])
    noexit = json.loads((work / "child-noexit.json").read_text()) \
        if (work / "child-noexit.json").exists() else {}
    check(status == 0 and noexit.get("lanes", 0) > 0 and "Sanitizer" not in err
          and "use-after-free" not in err,
          "a child ends without anton_destroy while a modulation runs: exit %d, "
          "%d lane samples, stderr %r" % (status, noexit.get("lanes", 0), err[-1500:]))
    for lfo in lfo_presets():
        print("-- the log, quiet (%s)" % lfo["name"])
        status, out, err = child(lib, "quiet", [work, lfo["path"]])
        check(status == 0 and out == "" and err == "",
              "a whole life in a child process writes nothing to stdout or stderr "
              "(exit %d, stdout %r, stderr %r)" % (status, out[-500:], err[-2000:]))
        quiet = json.loads((work / "child-quiet.json").read_text())
        check(quiet["createErrors"] == [],
              "a fresh card's anton_create logs no errors: %s" % quiet["createErrors"])
    lines, overflow = an.read_log()
    check((lines or overflow) and all(0 <= line[0] <= z.ANTON_LOG_DEBUG for line in lines),
          "the log ring: %d lines, each with a known level%s" % (
              len(lines), ", overflowed" if overflow else ""))
    check(an.read_log()[0] == [], "drained")
    t = time.time()
    an.destroy()
    check(time.time() - t < 5 * SLOW, "destroyed in %.2f s" % (time.time() - t))
    if not args.keep and not failures:
        shutil.rmtree(work, ignore_errors=True)
    print("%d failures" % len(failures) if failures else "all ok")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
