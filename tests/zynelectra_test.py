#!/usr/bin/env python3
"""zynelectra_test.py - libzynelectra.so through its Python wrapper
(zynlibs/zynelectra/zynelectra.py), as zynthian's engine will use it
(docs/zynthian-inprocess-plan.md, L1):

- a runtime in a temporary instance directory; the calls' errors (no source,
  a second runtime, the L3 calls);
- Send LFO (data/): its lane read from the lane table, its range, the page
  view (bounds, custom/hasPaint) and the pages; a value set, stepped, reset
  and a knob turned, each read back as a value event; the active value; the
  view events;
- state round trips with Send LFO and Euclidean 1.2: in the same runtime
  (state get, values changed, state set, state get: the same) and into a
  fresh runtime in a child process (one runtime per process);
- the log ring drained; nothing on stdout or stderr from the library (the
  child process's output is checked); unload; destroy.

    tests/zynelectra_test.py [--lib build/libzynelectra.so] [--jack]
    tests/zynelectra_test.py --lib build-asan/libzynelectra.so
    tests/zynelectra_test.py --lib build-tsan/libzynelectra.so

A sanitizer build of the library needs its runtime loaded first: the test
runs itself again with LD_PRELOAD set (the library's NEEDED libasan or
libtsan, from gcc -print-file-name). The presets come from data/ (or
$ELECTRA_DATA); without them those parts are skipped. --jack: also a JACK
client for the source (needs a JACK server).
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "zynelectra"))
import zynelectra as z  # noqa: E402

DATA = Path(os.environ.get("ELECTRA_DATA", REPO / "data"))
SEND_LFO = DATA / "Send LFO.eproj"
EUCLIDEAN = DATA / "Euclidean 1.2.eproj"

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
    except z.ZynElectraError as error:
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
    supp = HERE / "zynelectra-tsan.supp"
    env.setdefault("TSAN_OPTIONS", "halt_on_error=1:second_deadlock_stack=1:suppressions=%s" % supp)
    print("(running again with LD_PRELOAD=%s)" % path, flush=True)
    os.execve(sys.executable, [sys.executable] + sys.argv, env)


def wait_for(predicate, seconds):
    deadline = time.time() + seconds * SLOW
    while time.time() < deadline:
        result = predicate()
        if result:
            return result
        time.sleep(0.02)
    return predicate()


def collect_values(ze, seconds, until=None):
    events = []
    deadline = time.time() + seconds * SLOW
    while time.time() < deadline:
        got, _ = ze.read_values()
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
    client = jack.jack_client_open(b"zynelectra-test-lsp", 1, None)  # JackNoStartServer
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


def child(lib, mode, args):
    """Runs "--child MODE ARGS" in a fresh process (a fresh runtime): its
    stdout and stderr, and its exit status."""
    process = subprocess.run([sys.executable, str(Path(__file__)), "--lib", str(lib), "--child",
                              mode] + [str(a) for a in args],
                             capture_output=True, text=True, timeout=300)
    return process.returncode, process.stdout, process.stderr


def run_child(lib, mode, args):
    """The child's side: prints nothing; its result in a file."""
    ze = z.zynelectra(str(lib))
    work = Path(args[0])
    result = {}
    if mode == "restore":
        state, again = args[1], args[2]
        ze.create(str(work / "instance"), transport=z.ZE_TRANSPORT_INTERNAL, timeout_ms=120000)
        ze.state_set(0, state, timeout_ms=120000)
        time.sleep(0.5)
        ze.state_get(0, again, timeout_ms=60000)
        result["lanes"] = ze.lanes(0, timeout_ms=10000)
        result["log"] = [line for line in ze.read_log()[0]]
        ze.destroy()
    elif mode == "quiet":
        # the library's whole life, for the check that it writes nothing to
        # stdout or stderr
        ze.create(str(work / "instance"), transport=z.ZE_TRANSPORT_INTERNAL, timeout_ms=120000)
        ze.source_load(0, args[1], timeout_ms=120000)
        time.sleep(1)
        ze.page_view(0, timeout_ms=10000)
        ze.set_value(0, 1, 10, "value", timeout_ms=10000)
        ze.turn_pot(0, 1, 3, timeout_ms=10000)
        ze.state_get(0, str(work / "quiet.json"), timeout_ms=60000)
        ze.source_unload(0, timeout_ms=60000)
        result["log"] = len(ze.read_log()[0])
        ze.destroy()
    (work / ("child-%s.json" % mode)).write_text(json.dumps(result))
    return 0


def test_errors(ze):
    print("-- errors")
    ok, text = expect_error(z.ZE_ENOSOURCE, ze.page_view, 0)
    check(ok, "a page view without a source: ENOSOURCE (%s)" % text)
    ok, text = expect_error(z.ZE_EINVAL, ze.page_view, 99)
    check(ok, "slot 99: EINVAL (%s)" % text)
    for name, call in (("ze_request_paint", lambda: ze.libze.ze_request_paint(ze.rt, 0, 1)),
                       ("ze_touch_control",
                        lambda: ze.libze.ze_touch_control(ze.rt, 0, 1, 0, 0.0, 0.0, 0)),
                       ("ze_pot_control", lambda: ze.libze.ze_pot_control(ze.rt, 0, 1, 0, 1))):
        check(call() == z.ZE_ENOTIMPL, "%s: ENOTIMPL (L3)" % name)
    options = z.ze_options()
    ze.libze.ze_options_init(options)
    options.dir = b"/nonexistent-but-refused-first"
    check(not ze.libze.ze_create(options) and "one runtime per process" in ze.last_error(),
          "a second runtime: refused (%s)" % ze.last_error())
    ok, text = expect_error(z.ZE_EIO, ze.source_load, 0, "/nonexistent.epr")
    check(ok, "a missing preset: EIO (%s)" % text)


def test_send_lfo(ze, work, lib, jack):
    print("-- Send LFO")
    jackname = "zynelectra-test" if jack else None
    t = time.time()
    ze.source_load(0, SEND_LFO, jackname=jackname, timeout_ms=60000 * SLOW)
    check(True, "loaded in %.2f s" % (time.time() - t))

    # lanes: the table's latest sample, its sequence number growing
    lanes = wait_for(lambda: ze.read_lanes()[0], 3)
    check(lanes and lanes[0][0] == 0 and lanes[0][1] == "output",
          "a lane: slot 0, \"output\": %s" % lanes)
    samples = []
    seqs = []
    deadline = time.time() + 3.0
    while time.time() < deadline:
        got, overflow = ze.read_lanes()
        for slot, name, value, seq in got:
            if name == "output":
                samples.append(value)
                seqs.append(seq)
        time.sleep(0.01)
    check(len(samples) >= 50, "lane samples read at 100 Hz for 3 s: %d" % len(samples))
    check(all(b > a for a, b in zip(seqs, seqs[1:])), "their sequence numbers grow")
    check(samples and all(-1.0 <= v <= 1.0 for v in samples) and max(samples) - min(samples) > 1.0,
          "the samples are in -1..1 and swing (%.3f .. %.3f)" % (
              min(samples) if samples else 0, max(samples) if samples else 0))
    listing = ze.lanes(0)
    check(len(listing) == 1 and listing[0]["name"] == "output" and listing[0]["range"] == "-1..1"
          and listing[0]["samples"] > 50, "ze_lanes: output, range -1..1: %s" % listing)

    # the page view and the pages
    view = ze.page_view(0)
    check(view["page"] == {"id": 1, "name": "LFO"}, "page view: page 1 LFO: %s" % view["page"])
    controls = view["controls"]
    check(controls and all(isinstance(c["bounds"], list) and len(c["bounds"]) == 4
                           and all(isinstance(n, int) for n in c["bounds"]) for c in controls),
          "every control has bounds [x, y, w, h] (%d controls)" % len(controls))
    check(all(c.get("custom") is (c["type"] == "custom") and isinstance(c.get("hasPaint"), bool)
              for c in controls), "every control has custom and hasPaint")
    check(len(view["knobs"]) == 12, "12 knobs")
    pages = ze.pages(0)
    check(pages["current"] == 1 and [p["name"] for p in pages["pages"]] == ["LFO", "Config"],
          "pages: %s" % pages)
    other = ze.page_view(0, 2)
    check(other["page"]["id"] == 2 and all(k["controlId"] is None for k in other["knobs"]),
          "page 2's view: %s, no knobs" % other["page"])
    ok, text = expect_error(z.ZE_EREFUSED, ze.page_view, 0, 9)
    check(ok, "page 9: EREFUSED (%s)" % text)

    # input, and the value events
    rate = next(c for c in controls if c["id"] == 1)
    value = rate["values"][0]
    target = (value["min"] + value["max"]) // 2 + 3
    ze.read_values()
    ze.set_value(0, 1, target, "value")
    events = collect_values(ze, 2, lambda e: e[1] == 1 and e[3] == target)
    match = [e for e in events if e[1] == 1 and e[3] == target]
    check(match and match[-1][0] == 0 and match[-1][2] == "value"
          and match[-1][5] == z.ZE_ORIGIN_INTERNAL and match[-1][6] != "",
          "set_value 1 = %d: the value event came back: %s" % (target, match[-1:]))
    view = ze.page_view(0)
    now = next(c for c in view["controls"] if c["id"] == 1)["values"][0]["value"]
    check(now == target, "the page view shows it: %s" % now)
    ze.step_value(0, 1, 2, "value")
    events = collect_values(ze, 2, lambda e: e[1] == 1 and e[3] == target + 2)
    check(any(e[1] == 1 and e[3] == target + 2 for e in events), "step_value +2: %d" % (target + 2))
    ze.reset_value(0, 1, "value")
    events = collect_values(ze, 2, lambda e: e[1] == 1 and e[3] == value["default"])
    check(any(e[1] == 1 and e[3] == value["default"] for e in events),
          "reset_value: the default %s" % value["default"])
    ze.turn_pot(0, 1, 5, z.ZE_POT_WITH_TOUCH)
    events = collect_values(ze, 2, lambda e: e[1] == 1)
    check(any(e[1] == 1 and e[5] == z.ZE_ORIGIN_INTERNAL for e in events),
          "turn_pot 1 by 5: a value event of control 1: %s" % events[-1:])
    ze.touch_pot(0, 1, True)
    ze.touch_pot(0, 1, False)
    ze.set_active_value(0, 1, "value")
    ok, text = expect_error(z.ZE_EREFUSED, ze.set_active_value, 0, 1, "nope")
    check(ok, "set_active_value of a value it has not: EREFUSED (%s)" % text)
    ok, text = expect_error(z.ZE_EREFUSED, ze.set_value, 0, 999, 1, "value")
    check(ok, "set_value of control 999: EREFUSED (%s)" % text)
    check(ze.libze.ze_set_value(ze.rt, 0, 1, b"value", float(target), 0) == 0,
          "timeout 0: queued, not waited for")
    collect_values(ze, 0.5)

    # view events: the load's "controls changed" came, and page views changed
    view_events, overflow = ze.read_view()
    kinds = {e[1] for e in view_events}
    check(z.ZE_VIEW_CONTROLS_CHANGED in kinds and z.ZE_VIEW_CHANGED in kinds and not overflow,
          "view events: controls changed and view changed (%s)" % sorted(kinds))

    stats = ze.stats()
    check(stats["firmware"]["passes"] > 0 and stats["sources"] == [
        {"slot": 0, "jackname": jackname or ""}] and stats["rings"]["lanes"]
          ["count"] == 1, "stats: %s" % json.dumps(stats)[:200])
    if jack:
        check(stats["jack"]["running"] and stats["jack"]["client"] == jackname,
              "the JACK client %s runs: %s" % (jackname, stats["jack"]))
        ports = jack_ports("^%s:" % jackname)
        check(ports is not None and ports[0][:1] == ["%s:midi_out" % jackname]
              and ports[1][:1] == ["%s:Port 1 in" % jackname] and len(ports[0]) == 6
              and len(ports[1]) == 5,
              "its ports, midi_out and Port 1 in first: %s" % (ports,))

    # state: a round trip in this runtime, and into a fresh one
    ze.set_value(0, 1, target, "value")
    ze.turn_pot(0, 2, -9)
    time.sleep(0.3)
    saved_path = work / "sendlfo.json"
    ze.state_get(0, saved_path)
    saved = json.loads(saved_path.read_text())
    check(saved["format"] == "electra-state" and [p["slot"] for p in saved["presets"]] == [1]
          and saved["presets"][0]["name"] == "Send LFO", "state_get: Send LFO in slot 1")
    ze.set_value(0, 1, target - 7, "value")
    ze.turn_pot(0, 2, 15)
    time.sleep(0.3)
    t = time.time()
    ze.state_set(0, saved_path, timeout_ms=60000 * SLOW)
    check(True, "state_set in %.2f s" % (time.time() - t))
    ze.state_get(0, work / "sendlfo-again.json")
    same_state(saved, json.loads((work / "sendlfo-again.json").read_text()),
               "Send LFO round trip (same runtime)")
    now = next(c for c in ze.page_view(0)["controls"] if c["id"] == 1)["values"][0]["value"]
    check(now == target, "the restored value shows: %s" % now)
    status, out, err = child(lib, "restore", [work, saved_path, work / "sendlfo-child.json"])
    check(status == 0, "the fresh runtime restored it (exit %d) %s" % (status, err[-2000:]))
    if status == 0:
        same_state(saved, json.loads((work / "sendlfo-child.json").read_text()),
                   "Send LFO round trip (fresh runtime)")
        lanes = json.loads((work / "child-restore.json").read_text())["lanes"]
        check([l["name"] for l in lanes] == ["output"], "its lane: %s" % lanes)


def test_euclidean(ze, work, lib):
    print("-- Euclidean 1.2")
    t = time.time()
    ze.source_load(0, EUCLIDEAN, timeout_ms=60000 * SLOW)
    check(True, "loaded in place of Send LFO in %.2f s" % (time.time() - t))
    pages = ze.pages(0)
    check(len(pages["pages"]) >= 1, "pages: %s" % [p["name"] for p in pages["pages"]])
    view = ze.page_view(0)
    painted = [c["id"] for c in view["controls"] if c["hasPaint"]]
    check(painted and all(c["custom"] for c in view["controls"] if c["hasPaint"]),
          "Custom controls with a paint callback (the step grids): %s" % painted)
    for pot, steps in ((1, 12), (2, -20), (3, 30), (7, 15)):
        ze.turn_pot(0, pot, steps)
    time.sleep(0.5)
    # Euclidean writes its pattern state (its Lua data) when it ends, which a
    # restore makes it do: one restore first, so the state compared has it
    # (tests/engine_test.py calls persistPatternState() over the control
    # port for the same reason)
    saved_path = work / "euclidean.json"
    ze.state_get(0, saved_path, timeout_ms=30000 * SLOW)
    ze.state_set(0, saved_path, timeout_ms=60000 * SLOW)
    time.sleep(0.5)
    ze.state_get(0, saved_path, timeout_ms=30000 * SLOW)
    saved = json.loads(saved_path.read_text())
    check(saved["presets"][0]["name"] == "Euclidean 1.2" and saved["presets"][0]["lua"]
          and saved["presets"][0]["data"],
          "state_get: Euclidean with its script and data (%d bytes)" % len(saved_path.read_text()))
    for pot, steps in ((1, -5), (3, -10)):
        ze.turn_pot(0, pot, steps)
    time.sleep(0.3)
    ze.state_set(0, saved_path, timeout_ms=60000 * SLOW)
    ze.state_get(0, work / "euclidean-again.json", timeout_ms=30000 * SLOW)
    same_state(saved, json.loads((work / "euclidean-again.json").read_text()),
               "Euclidean round trip (same runtime)")
    status, out, err = child(lib, "restore", [work, saved_path, work / "euclidean-child.json"])
    check(status == 0, "the fresh runtime restored it (exit %d) %s" % (status, err[-2000:]))
    if status == 0:
        same_state(saved, json.loads((work / "euclidean-child.json").read_text()),
                   "Euclidean round trip (fresh runtime)")


def main():
    global SLOW
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--lib", default=os.environ.get("ZYNELECTRA_LIB",
                                                        str(REPO / "build" / "libzynelectra.so")))
    parser.add_argument("--jack", action="store_true", help="a JACK client for the source")
    parser.add_argument("--keep", action="store_true", help="keep the work directory")
    parser.add_argument("--child", nargs="+", help=argparse.SUPPRESS)
    args = parser.parse_args()
    lib = Path(args.lib).resolve()
    preload_sanitizer(lib)
    SLOW = 4 if needed_sanitizer(lib) else 1
    if args.child:
        return run_child(lib, args.child[0], args.child[1:])

    work = Path(tempfile.mkdtemp(prefix="zynelectra-test-"))
    print("library %s, work %s" % (lib, work), flush=True)
    ze = z.zynelectra(str(lib))
    print("version %s" % ze.version())
    check(ze.libze.ze_api_version() == z.ZE_API_VERSION, "api version %d" % z.ZE_API_VERSION)
    t = time.time()
    ze.create(str(work / "instance"), transport=z.ZE_TRANSPORT_JACK if args.jack
              else z.ZE_TRANSPORT_INTERNAL, timeout_ms=120000)
    check((work / "instance" / "card").is_dir(), "created in %.2f s: the card in the instance "
          "directory" % (time.time() - t))
    test_errors(ze)
    if SEND_LFO.exists() and EUCLIDEAN.exists():
        test_send_lfo(ze, work, lib, args.jack)
        test_euclidean(ze, work, lib)
        print("-- unload, the log, quiet")
        ze.source_unload(0, timeout_ms=30000 * SLOW)
        ok, text = expect_error(z.ZE_ENOSOURCE, ze.page_view, 0)
        check(ok, "unloaded: ENOSOURCE (%s)" % text)
        check(not (work / "instance" / "card" / "ctrlv2" / "p000.epr").exists(),
              "its files left the card")
        if args.jack:
            ports = jack_ports("^zynelectra-test:")
            check(ports == ([], []), "its JACK client is gone: %s" % (ports,))
        status, out, err = child(lib, "quiet", [work, SEND_LFO])
        check(status == 0 and out == "" and err == "",
              "a whole life in a child process writes nothing to stdout or stderr "
              "(exit %d, stdout %r, stderr %r)" % (status, out[-500:], err[-2000:]))
    else:
        print("SKIP the presets: no %s (set ELECTRA_DATA)" % DATA)
    lines, overflow = ze.read_log()
    check(any("zynelectra" in line[2] for line in lines) or overflow,
          "the log ring: %d lines (the host's own among them)%s" % (
              len(lines), ", overflowed" if overflow else ""))
    check(ze.read_log()[0] == [], "drained")
    t = time.time()
    ze.destroy()
    check(time.time() - t < 5 * SLOW, "destroyed in %.2f s" % (time.time() - t))
    if not args.keep and not failures:
        shutil.rmtree(work, ignore_errors=True)
    print("%d failures" % len(failures) if failures else "all ok")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
