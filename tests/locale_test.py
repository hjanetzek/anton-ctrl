#!/usr/bin/env python3
"""locale_test.py - libanton's numbers in the C locale, whatever the host
process's locale is (include/anton.h, host/core/hostlocale.h). A host that
sets its locale from the environment (Qt: setlocale(LC_ALL, "")) under
LC_NUMERIC=de_DE.UTF-8 made printf write "0,123" into anton_stats's JSON
(zynthian's engine then read no port routes) and Lua's tostring(0.5) "0,5".

The process's locale set to one with a decimal comma (de_DE.UTF-8, or
$ANTON_TEST_LOCALE) before the runtime is made, then:

- through the library (ctypes, zynlibs/anton/anton.py): the locale fixture
  (tests/fixtures/locale: fractional numbers in the preset too) and LANE LFO (tests/fixtures/lanelfo) loaded;
  anton_stats, anton_page_view, anton_pages, anton_lanes (the lane's
  min and max, its timing) and the state JSON parse as JSON with their
  numbers; Lua's conversions (tostring, string.format, .., tonumber, a
  literal, json.decode and json.encode) with a decimal point, numbers to
  text and back (tonumber(tostring(0.5)), tonumber("0.5"), a hex float,
  %e %g %a; "0,5" no number) and "B" < "a" (bytes, no collation); the
  formatters' texts in the page view and a value event ("0.5", "0.25",
  "-0.5 dB"); the persisted data {"tenth": 0.7} in the state, and a state
  whose data is {"tenth": 0.35} restored (Lua reads 0.35 back); a port map
  given and read back from anton_stats (zynthian's routes);
- anton.lv2 in build/lv2_harness --serve with ANTON_HARNESS_LOCALE set (the
  host process's printf writes "0,5"): the shipped Basic LFO's VIEW in the
  shared memory with its rate "N.NN Hz", its PAGES (skipped without the
  harness).

Exit 77 (a skip) when no such locale is installed (CI containers without
glibc's locales; musl's printf is C-numeric whatever the locale).

    tests/locale_test.py [--lib build/libanton.so] [--build build]
"""
import argparse
import ctypes
import json
import locale
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "zynlibs" / "anton"))
import anton as z  # noqa: E402

FIXTURE = HERE / "fixtures" / "locale" / "locale.epr"
LFO = HERE / "fixtures" / "lanelfo" / "lanelfo.epr"
CANDIDATES = ["de_DE.UTF-8", "de_DE.utf8", "de_DE", "fr_FR.UTF-8", "fr_FR.utf8", "nl_NL.UTF-8",
              "es_ES.UTF-8", "it_IT.UTF-8", "ru_RU.UTF-8"]
LUA_LINE = ("locale tostring 0.5 format 1.250 concat 0.25 tonumber 0.75 literal 2.5 "
            "decode 0.125 encode [0.375]")
ROUNDTRIP = "locale roundtrip true true true true true true true 1.500000e+00 0.25 0x1.8p+0"
COMMA = re.compile(r"\d,\d")
failures = []


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


def libc_printf(value=0.5):
    """value as this process's printf writes it (its C locale, not Python's)"""
    buffer = ctypes.create_string_buffer(32)
    ctypes.CDLL(None).snprintf(buffer, 32, b"%.1f", ctypes.c_double(value))
    return buffer.value.decode()


def comma_locale():
    """the first installed locale with a decimal comma (set for the whole process), or None"""
    wanted = os.environ.get("ANTON_TEST_LOCALE")
    for name in [wanted] if wanted else CANDIDATES:
        try:
            locale.setlocale(locale.LC_ALL, name)
        except locale.Error:
            continue
        if locale.localeconv()["decimal_point"] == "," and libc_printf() == "0,5":
            return name
        locale.setlocale(locale.LC_ALL, "C")
    return None


def raw_json(an, name, function, *args):
    """a call's JSON text as the library wrote it, and it parsed (None: not JSON)"""
    pointer = ctypes.c_void_p()
    result = function(*args, ctypes.byref(pointer)) if name == "anton_stats" else \
        function(*args[:-1], ctypes.byref(pointer), args[-1])
    if result != 0 or not pointer.value:
        return "", None
    try:
        text = ctypes.string_at(pointer.value).decode("utf-8", "replace")
    finally:
        an.libanton.anton_free(pointer)
    try:
        return text, json.loads(text)
    except ValueError as e:
        print("     %s: %s: %s" % (name, e, text[:300]))
        return text, None


def texts(view):
    return {c["name"]: v.get("text") for c in view.get("controls", []) for v in c.get("values", [])}


LOG = []


def lua_lines(an):
    """the log so far (kept: wait_for looks into all of it)"""
    lines, _ = an.read_log()
    LOG.extend(t[len("lua: "):] if t.startswith("lua: ") else t for _, _, t in lines)
    return LOG


def wait_for(an, prefix, timeout=5.0):
    """the log's lines that start with prefix, once there are any; taken out of the log"""
    end = time.time() + timeout
    while True:
        seen = [t for t in lua_lines(an) if t.startswith(prefix)]
        if seen or time.time() > end:
            LOG[:] = [t for t in LOG if not t.startswith(prefix)]
            return seen
        time.sleep(0.05)


def test_library(lib, work):
    an = z.anton(lib)
    L = an.libanton
    rt = None
    an.create(work)
    rt = an.rt
    try:
        print("-- the library in a process whose locale has a decimal comma")
        an.source_load(0, str(FIXTURE), timeout_ms=30000)
        lua = wait_for(an, "locale tostring")
        check(lua == [LUA_LINE], "Lua's conversions with a decimal point (%s)" % lua)
        lua = wait_for(an, "locale roundtrip")
        check(lua == [ROUNDTRIP], "numbers to text and back in Lua: tonumber(tostring(0.5)), "
              "tonumber(\"0.5\"), a hex float, \"0,5\" no number, \"B\" < \"a\" (bytes), "
              "%%e %%g %%a (%s)" % lua)
        an.source_load(1, str(LFO), timeout_ms=30000)
        time.sleep(1.0)

        text, stats = raw_json(an, "anton_stats", L.anton_stats, rt)
        check(stats is not None, "anton_stats parses as JSON")
        if stats:
            fw = stats.get("firmware", {})
            check(isinstance(fw.get("load"), float) and isinstance(fw.get("longestStallMs"), float),
                  "its firmware load and stall times numbers (%s, %s)"
                  % (fw.get("load"), fw.get("longestStallMs")))

        text, view = raw_json(an, "anton_page_view", L.anton_page_view, rt, 0, 0, 2000)
        check(view is not None, "anton_page_view parses as JSON")
        shown = texts(view or {})
        check(shown == {"HALF": "0.5", "GAIN": "0.25", "DB": "-0.5 dB"},
              "the formatters' texts with a decimal point (%s)" % shown)
        _, pages = raw_json(an, "anton_pages", L.anton_pages, rt, 0, 2000)
        check(pages is not None and [p["name"] for p in pages["pages"]] == ["NUMBERS"],
              "anton_pages parses as JSON")

        text, lanes = raw_json(an, "anton_lanes", L.anton_lanes, rt, 1, 2000)
        check(lanes is not None, "anton_lanes parses as JSON")
        lane = (lanes or [{}])[0]
        timing = lane.get("timing") or {}
        # (numbers, not strings: a mean of exactly 20 ms is written 20, an int)
        check(isinstance(lane.get("max"), (int, float)) and 0 < lane["max"] <= 1
              and isinstance(timing.get("meanMs"), (int, float)) and 15 < timing["meanMs"] < 25,
              "the LFO lane's max and its mean interval numbers (%s, %s ms)"
              % (lane.get("max"), timing.get("meanMs")))
        check(not COMMA.search(text), "no decimal comma in it")

        print("-- a value event and the state")
        an.read_values()
        an.set_value(0, 1, 7)
        events = []
        end = time.time() + 2
        while time.time() < end and not events:
            events = [e for e in an.read_values()[0] if e[0] == 0 and e[1] == 1]
            time.sleep(0.02)
        check(events and events[-1][6] == "0.7" and events[-1][3] == 7,
              "HALF set to 7: its value event's text 0.7 (%s)" % events)
        state = Path(work) / "locale-state.json"
        an.state_get(0, state)
        try:
            saved = json.loads(state.read_text())
        except ValueError as e:
            saved = None
            print("     " + str(e))
        check(saved is not None, "the state parses as JSON")
        data = saved and saved["presets"][0].get("data")
        check(data and json.loads(data) == {"tenth": 0.7},
              "the persisted data in it, written by json.encode ({\"tenth\":0.7}: %s)" % data)
        if saved:
            saved["presets"][0]["data"] = json.dumps({"tenth": 0.35})
            state.write_text(json.dumps(saved))
            an.state_set(0, state)
            lua = wait_for(an, "locale recalled")
            check(lua == ["locale recalled 0.35"], "a state with {\"tenth\": 0.35} restored: "
                  "Lua reads 0.35 back (%s)" % lua)
            shown = texts(an.page_view(0))
            check(shown.get("HALF") == "0.7", "its values: HALF 0.7 (%s)" % shown)

        print("-- a port map, read back from anton_stats (zynthian's port routes)")
        an.source_ports(0, {"outputs": {"midi1": {"label": "Chain", "to": "chain"},
                                        "usbdev1": {"label": "Off", "to": None}}})
        _, stats = raw_json(an, "anton_stats", L.anton_stats, rt)
        source = stats and [s for s in stats["sources"] if s["slot"] == 0][0]
        outputs = source and source["ports"]["outputs"]
        check(outputs and outputs["midi1"]["to"] == "chain" and outputs["midi1"]["label"] == "Chain"
              and outputs["usbdev1"]["to"] is None,
              "its routes and labels (%s)" % (outputs and {k: v["to"] for k, v in outputs.items()}))
        check(libc_printf() == "0,5", "the process's own printf still writes 0,5 (its locale untouched)")
    finally:
        an.destroy()


def test_plugin(build, work):
    harness = build / "lv2_harness"
    if not harness.exists() or not (build / "anton.lv2" / "anton.so").exists():
        print("SKIP the plugin: no %s or anton.lv2 (LV2 off)" % harness)
        return
    import anton_shm as A
    print("-- anton.lv2 in a host whose locale has a decimal comma (lv2_harness --serve)")
    env = dict(os.environ, ANTON_SHM_DIR=work, ANTON_HARNESS_LOCALE=locale.setlocale(locale.LC_NUMERIC))
    p = subprocess.Popen([str(harness), str(build / "anton.lv2"), "--serve"], stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=env)

    def cmd(line):
        p.stdin.write(line + "\n")
        p.stdin.flush()
        while True:
            out = p.stdout.readline()
            if not out:
                raise RuntimeError("the harness ended at %r" % line)
            if out.startswith("done"):
                return out.split()[1:]

    reader = None
    try:
        answer = cmd("locale")
        check(answer[2:] == ["0,5"], "the host process's printf writes 0,5 (%s)" % answer)
        check(cmd("new") == ["inst", "0"], "an instance")
        cmd("preset 0 Automation/Basic_LFO.eproj")
        cmd("activate 0")
        end = time.time() + 30
        while time.time() < end and cmd("slot 0")[2] == "-1":
            time.sleep(0.05)
        reader = A.AntonShm(p.pid, shm_dir=work)
        end = time.time() + 10
        while time.time() < end and not (reader.attached and reader.view and reader.pages):
            reader.poll()
            time.sleep(0.02)
        view = reader.view or {}
        check(bool(view.get("controls")) and reader.pages is not None, "VIEW and PAGES read and parsed")
        shown = texts(view)
        rate = [t for t in shown.values() if t and t.endswith(" Hz")]
        check(rate and all(re.fullmatch(r"\d+\.\d+ Hz", t) for t in rate),
              "the rate with a decimal point (%s)" % rate)
        check(not any(t and COMMA.search(t) for t in shown.values()),
              "no text with a decimal comma (%s)" % shown)
    finally:
        if reader:
            reader.close()
        try:
            p.stdin.write("quit\n")
            p.stdin.flush()
            p.communicate(timeout=60)
        except (BrokenPipeError, subprocess.TimeoutExpired, ValueError):
            p.kill()
            p.communicate()
    check(p.returncode == 0, "the harness ended (exit %s)" % p.returncode)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--lib", default=str(REPO / "build" / "libanton.so"))
    parser.add_argument("--build", default=str(REPO / "build"))
    args = parser.parse_args()
    name = comma_locale()
    if not name:
        print("SKIP: no locale with a decimal comma installed (tried %s; e.g. locale-gen "
              "de_DE.UTF-8; musl's printf is C-numeric anyway)"
              % (os.environ.get("ANTON_TEST_LOCALE") or ", ".join(CANDIDATES)))
        return 77
    print("-- the process's locale: %s (printf writes %s)" % (name, libc_printf()))
    work = tempfile.mkdtemp(prefix="locale_test.")
    shm = tempfile.mkdtemp(prefix="locale_test.shm.", dir="/dev/shm" if os.access("/dev/shm", os.W_OK)
                           else None)
    try:
        test_library(args.lib, work)
        test_plugin(Path(args.build), shm)
    finally:
        shutil.rmtree(work, ignore_errors=True)
        shutil.rmtree(shm, ignore_errors=True)
    print("%d FAILED" % len(failures) if failures else "all passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
