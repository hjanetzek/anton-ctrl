#!/usr/bin/env python3
"""engine_test.py - build/anton as a zynthian engine runs it (README "Running
as a zynthian engine"), without JACK (tests/jack_test.py has that):

- instances: --instance DIR (its own card and EEPROM, headless, a free
  control port with --port 0), the ready line on stdout with that port;
  nothing written outside DIR; --client-name names the ALSA client (when
  there is a sequencer);
- the lane tap: lanes list, lanes subscribe (every pipe's latest sample as
  "lane BANK SLOT NAME VALUE" datagrams at the source's rate, or RATE when
  that is lower; the shape is the preset's), lanes unsubscribe;
- state get / state set: inline and by file; the round trip into a fresh
  instance gives the same values, the same Lua data and the same behaviour
  (the pipe's name from the data, the LFO's frequency from the values), a
  pinned preset pinned again;
- an LFO preset's and a step grid preset's round trips: LANE LFO's LFO at
  its rate and shape, its data written as a preset writes it and read back
  at a reload, the same LFO after a restore; STEP GRID's state (larger than
  a datagram: state get FILE), the same screen after a restore. Both are
  ours (tests/fixtures/lanelfo, tests/fixtures/stepgrid; made for CI, which
  has no data/); with data/ (or $ANTON_DATA, the community presets) the same
  with Send LFO and Euclidean 1.2 as well.

    PORT=5830 tests/engine_test.py          (uses PORT .. PORT+9)
    ANTON=build-asan/anton tests/engine_test.py
"""
import json
import math
import os
import re
import select
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
sys.path.insert(0, str(REPO / "tools"))
import anton_png  # noqa: E402

ANTON = Path(os.environ.get("ANTON", REPO / "build" / "anton")).resolve()
PORT = int(os.environ.get("PORT", "5830"))
WORK = Path(os.environ.get("WORK", HERE / "build" / "engine"))
DATA = Path(os.environ.get("ANTON_DATA", REPO / "data"))
SLOW = "asan" in str(ANTON) or "tsan" in str(ANTON)
SOURCE = REPO / "tests/fixtures/engine/source.epr"
SENDER = REPO / "tests/fixtures/pipes/sender.epr"
# The LFO and step grid presets the round trips run on: ours always (they
# are about Anton's state, lanes and screen, which CI must cover), the
# community's with data/ as well. An LFO: its file, name, stem, its data as
# its own Config would persist it; a step grid: its file, name, stem, the Lua
# call that persists its patterns.
LFOS = [{"path": REPO / "tests/fixtures/lanelfo/lanelfo.epr", "name": "LANE LFO",
         "stem": "lanelfo", "config": {"pipeName": "wobble", "label": "the tests' LFO"}},
        {"path": DATA / "Send LFO.eproj", "name": "Send LFO", "stem": "sendlfo",
         "config": {"pipeName": "wobble", "output": 1, "channel": 3, "controller": 7,
                    "bits14": False, "ccRate": 0, "send": False, "synced": False}}]
GRIDS = [{"path": REPO / "tests/fixtures/stepgrid/stepgrid.epr", "name": "STEP GRID",
          "stem": "stepgrid", "persist": "saveBank()"},
         {"path": DATA / "Euclidean 1.2.eproj", "name": "Euclidean 1.2", "stem": "euclidean",
          "persist": "persistPatternState()"}]

failures = []
processes = []


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message)
    if not condition:
        failures.append(message)
    return condition


def ctl(port, command, timeout=None):
    timeout = timeout or (60.0 if SLOW else 10.0)
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(timeout)
    try:
        s.sendto(command.encode(), ("127.0.0.1", port))
        return s.recv(65536).decode(errors="replace")
    except socket.timeout:
        return None
    finally:
        s.close()


class Instance:
    def __init__(self, name, port, *args, midi="none"):
        self.directory = WORK / name
        self.log = WORK / (name + ".log")
        command = [str(ANTON), "--instance", str(self.directory), "--port", str(port),
                   "--midi", midi, *map(str, args)]
        self.process = subprocess.Popen(command, stdout=subprocess.PIPE,
                                        stderr=open(self.log, "w"), text=True, cwd=WORK)
        processes.append(self)
        self.ready = None
        end = time.time() + (150 if SLOW else 30)
        while time.time() < end and self.ready is None:
            r, _, _ = select.select([self.process.stdout], [], [], 0.2)
            if r:
                line = self.process.stdout.readline()
                if not line:
                    break
                if line.startswith("ready "):
                    self.ready = line.strip()
        match = re.search(r"port=(\d+)", self.ready or "")
        self.port = int(match.group(1)) if match else port

    def __call__(self, command, timeout=None):
        return ctl(self.port, command, timeout)

    def quit(self):
        if self.process.poll() is None:
            self("quit")
            try:
                self.process.wait(timeout=20)
            except subprocess.TimeoutExpired:
                self.process.kill()


def listen(seconds, port, start=None):
    """The lane datagrams that arrive on port for seconds: [(time, line)]."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.bind(("127.0.0.1", port))
    s.settimeout(0.2)
    if start:
        start()
    got = []
    end = time.time() + seconds
    while time.time() < end:
        try:
            data, _ = s.recvfrom(2048)
            got.append((time.time(), data.decode()))
        except socket.timeout:
            pass
    s.close()
    return got


def lane_values(datagrams, name):
    out = []
    for t, line in datagrams:
        words = line.split()
        if len(words) == 5 and words[0] == "lane" and words[3] == name:
            out.append((t, float(words[4])))
    return out


def fit_sine(samples):
    """(frequency, amplitude, rms residual) of the best sine through samples
    (time, value), by a search over the frequency and least squares for the
    rest."""
    if len(samples) < 10:
        return 0, 0, 1
    t0 = samples[0][0]
    ts = [t - t0 for t, _ in samples]
    vs = [v for _, v in samples]
    best = None
    for step in range(10, 400):
        f = step * 0.01
        s = [math.sin(2 * math.pi * f * t) for t in ts]
        c = [math.cos(2 * math.pi * f * t) for t in ts]
        ss = sum(x * x for x in s)
        cc = sum(x * x for x in c)
        sc = sum(x * y for x, y in zip(s, c))
        vs_ = sum(x * y for x, y in zip(s, vs))
        vc = sum(x * y for x, y in zip(c, vs))
        det = ss * cc - sc * sc
        if det == 0:
            continue
        a = (vs_ * cc - vc * sc) / det
        b = (vc * ss - vs_ * sc) / det
        rms = math.sqrt(sum((v - a * x - b * y) ** 2 for v, x, y in zip(vs, s, c)) / len(vs))
        if best is None or rms < best[2]:
            best = (f, math.hypot(a, b), rms)
    return best


def state_of(instance, path):
    reply = instance("state get %s" % path, timeout=30)
    if not reply or not reply.startswith("ok "):
        return None
    return json.loads(Path(path).read_text())


def restore(instance, path):
    return instance("state set %s" % path, timeout=60) or "no reply"


def same_presets(a, b, label, keys=("slot", "name", "foreground", "pinned", "suspended", "epr",
                                    "lua", "data", "performance", "values")):
    pa = {p["slot"]: p for p in a["presets"]}
    pb = {p["slot"]: p for p in b["presets"]}
    check(sorted(pa) == sorted(pb), "%s: the same slots %s / %s" % (label, sorted(pa), sorted(pb)))
    for slot in pa:
        if slot not in pb:
            continue
        differ = [k for k in keys if pa[slot].get(k) != pb[slot].get(k)]
        check(not differ, "%s: slot %d the same (%s)" % (label, slot, ", ".join(differ) or keys))


def lfo_of(instance, listen_port, name, seconds=3.0):
    datagrams = listen(seconds, listen_port,
                       lambda: instance("lanes subscribe 127.0.0.1:%d" % listen_port))
    instance("lanes unsubscribe")
    return lane_values(datagrams, name)


def test_instance_and_ready():
    print("-- instances and the ready line")
    one = Instance("one", 0, "--load", SOURCE)
    check(one.ready is not None and re.match(r"ready port=\d+ midi=none transport=midi pid=\d+$",
                                             one.ready) is not None,
          "ready line (port 0: a free port): %s" % one.ready)
    check(one.port != 0 and one("ping") == "pong", "the ready line's port answers: %d" % one.port)
    check((one.directory / "card" / "ctrlv2" / "p000.epr").exists()
          and (one.directory / "card.eeprom").exists(), "the card and EEPROM are in the instance")
    check(sorted(p.name for p in WORK.iterdir() if p.is_dir()) == ["one"],
          "nothing else written in the working directory")
    check(one("contexts") == "context 1 1 foreground ENGINE SOURCE", "the preset is up")
    return one


def test_alsa_name():
    print("-- --client-name with ALSA")
    if not os.access("/dev/snd/seq", os.R_OK) or not shutil.which("aconnect"):
        print("skip (no ALSA sequencer)")
        return
    name = "m3 engine %d" % os.getpid()
    alsa = Instance("alsa", PORT + 9, "--client-name", name, midi="alsa")
    clients = subprocess.run(["aconnect", "-l"], capture_output=True, text=True).stdout
    check("'%s'" % name in clients, "the ALSA client is named %r" % name)
    check(alsa.ready and alsa.ready.endswith("client=" + name), "ready line: %s" % alsa.ready)
    alsa.quit()


def test_lanes(one):
    print("-- the lane tap")
    listing = one("lanes list")
    check(re.match(r"^lane 1 1 lfo sent \d+ min \S+ max \S+ range \S+$", listing or "")
          is not None, "lanes list: %s" % listing)
    reply = one("lanes subscribe 127.0.0.1:%d" % (PORT + 1))
    check(reply == "ok lanes 127.0.0.1:%d rate 200" % (PORT + 1), "subscribe: %s" % reply)
    one("lanes unsubscribe")
    samples = lfo_of(one, PORT + 1, "lfo", 3.0)
    rate = len(samples) / 3.0
    check(80 <= rate <= 110, "the source's 100 samples a second arrive: %.1f/s" % rate)
    listing = one("lanes list") or ""
    check(re.match(r"^lane 1 1 lfo sent \d+ min -0\.7\d+ max 0\.7\d+ range -1\.\.1$", listing)
          is not None, "after a cycle, the range seen: %s" % listing)
    f, a, rms = fit_sine(samples)
    check(abs(f - 1.0) < 0.06 and abs(a - 100 / 127) < 0.05 and rms < 0.06,
          "a 1 Hz sine of amplitude 0.79: %.2f Hz, %.3f, rms %.3f" % (f, a, rms))
    datagrams = listen(2.0, PORT + 1,
                       lambda: one("lanes subscribe 127.0.0.1:%d 25" % (PORT + 1)))
    rate = len(lane_values(datagrams, "lfo")) / 2.0
    check(20 <= rate <= 27, "RATE 25: %.1f/s" % rate)
    check(all(re.match(r"^lane 1 1 lfo -?[0-9.e-]+$", line) for _, line in datagrams),
          "the datagrams: %s" % (datagrams[0][1] if datagrams else None))
    check(one("lanes unsubscribe") == "ok", "unsubscribe")
    time.sleep(0.2)
    check(not listen(0.5, PORT + 1), "no datagrams after unsubscribe")


def test_state_fixture(one):
    print("-- state get / state set (the fixture)")
    one("pot 1 4")                          # RATE up from 64: RATE / 64 Hz
    one("lua 1 setPipeName(\"wobble\")")    # the preset's own: persisted
    time.sleep(0.5)
    inline = one("state get")
    check(inline is not None and inline.startswith("{\"format\":\"electra-state\""),
          "state get inline (%d bytes)" % len(inline or ""))
    saved = state_of(one, WORK / "fixture.json")
    check(saved is not None, "state get FILE")
    if not saved:
        return
    check(json.loads(inline) == saved, "inline and file the same")
    preset = saved["presets"][0]
    check(preset["data"] == json.dumps({"pipeName": "wobble"}, separators=(",", ":"))
          or json.loads(preset["data"]) == {"pipeName": "wobble"}, "data: %s" % preset["data"])
    values = {p["parameterNumber"]: p["midiValue"] for p in preset["values"]["parameters"]}
    rate = values.get(1) or 0
    check(64 < rate <= 127, "RATE in the values: %s" % rate)
    before = lfo_of(one, PORT + 1, "wobble")

    two = Instance("two", PORT + 2)
    reply = restore(two, WORK / "fixture.json")
    check(reply.startswith("ok state restored foreground 1"), "state set FILE: %s" % reply)
    again = state_of(two, WORK / "fixture-again.json")
    same_presets(saved, again, "fixture round trip")
    check((two("lanes list") or "").startswith("lane 1 1 wobble"),
          "the pipe's name from the data: %s" % two("lanes list"))
    after = lfo_of(two, PORT + 3, "wobble")
    fb, ab, _ = fit_sine(before)
    fa, aa, rms = fit_sine(after)
    check(abs(fb - rate / 64) < 0.08 and abs(fa - fb) < 0.08 and abs(aa - ab) < 0.05 and rms < 0.06,
          "the same LFO: %.2f Hz / %.2f Hz" % (fb, fa))
    two.quit()

    # back into the instance it came from, which runs the same slot (a reload)
    one("pot 1 -12")
    one("lua 1 setPipeName(\"other\")")
    time.sleep(0.3)
    reply = restore(one, WORK / "fixture.json")
    check(reply.startswith("ok state restored foreground 1"), "state set into a running slot: %s"
          % reply)
    same_presets(saved, state_of(one, WORK / "fixture-back.json"), "restored in place")
    check((one("lanes list") or "").startswith("lane 1 1 wobble"), "the pipe's name again")

    # inline: the state in the datagram
    three = Instance("three", PORT + 4)
    reply = three("state set " + inline, timeout=60)
    check((reply or "").startswith("ok state restored"), "state set {JSON}: %s" % reply)
    same_presets(saved, state_of(three, WORK / "fixture-inline.json"), "inline round trip")
    three.quit()


def test_state_pinned():
    print("-- state with a pinned preset")
    four = Instance("four", PORT + 5, "--load", SOURCE, "--load", SENDER, "--slot", "2",
                    "--load", SOURCE, "--slot", "1", "--pin", "2")
    time.sleep(1)
    check(four("contexts") == "context 1 1 foreground ENGINE SOURCE\ncontext 1 2 pinned PIPE SENDER",
          "pinned: %s" % four("contexts"))
    saved = state_of(four, WORK / "pinned.json")
    four.quit()
    five = Instance("five", PORT + 6)
    reply = restore(five, WORK / "pinned.json")
    check(reply == "ok state restored foreground 1 pinned 1", "state set: %s" % reply)
    check(five("contexts") == "context 1 1 foreground ENGINE SOURCE\ncontext 1 2 pinned PIPE SENDER",
          "pinned again: %s" % five("contexts"))
    check(re.search(r"lane 1 2 ramp sent \d+ min 0 max 0\.\d+ range 0\.\.1",
                    five("lanes list") or "") is not None, "the pinned one's pipe, 0..1: %s" %
          five("lanes list"))
    same_presets(saved, state_of(five, WORK / "pinned-again.json"), "pinned round trip",
                 keys=("slot", "name", "foreground", "pinned", "epr", "lua", "data"))
    five.quit()


def copy_preset(path, stem):
    """the preset (and its .lua) copied to WORK: the control port's load
    takes a path without spaces"""
    copy = WORK / (stem + path.suffix)
    shutil.copy(path, copy)
    if path.with_suffix(".lua").exists():
        shutil.copy(path.with_suffix(".lua"), copy.with_suffix(".lua"))
    return copy


def test_send_lfo(preset):
    name, stem = preset["name"], preset["stem"]
    print("-- %s (%s)" % (name, preset["path"].name))
    eproj = copy_preset(preset["path"], stem)
    lfo = Instance(stem, PORT + 5, "--load", eproj)
    check(lfo("contexts") == "context 1 1 foreground %s" % name, "loaded: %s" % lfo("contexts"))
    samples = lfo_of(lfo, PORT + 7, "output", 4.0)
    rate = len(samples) / 4.0
    check(40 <= rate <= 55, "%s's 50 samples a second arrive: %.1f/s" % (name, rate))
    listing = lfo("lanes list") or ""
    check(re.match(r"^lane 1 1 output sent \d+ min -0\.9\d* max 0\.9\d* range -1\.\.1", listing)
          is not None, "%s's lane is -1..1: %s" % (name, listing))
    f, a, rms = fit_sine(samples)
    check(f > 0.15 and a > 0.9 and rms < 0.08,
          "%s's LFO is a sine (SINE, the default): %.2f Hz, amplitude %.2f, rms %.3f" % (
              name, f, a, rms))
    # its data as its Config page would write it, read back at a reload
    config = preset["config"]
    lfo("lua 1 persistJson(json.encode(%s))" % (
        "{" + ",".join("%s=%s" % (k, json.dumps(v)) for k, v in config.items()) + "}"))
    time.sleep(0.3)
    check(lfo("load %s 1" % eproj, timeout=30) == "ok slot 1", "reloaded")
    time.sleep(2)
    lfo("pot 1 20")
    lfo("pot 2 -9")
    time.sleep(0.5)
    saved = state_of(lfo, WORK / ("%s.json" % stem))
    before = lfo_of(lfo, PORT + 7, "wobble", 4.0)
    lfo.quit()
    check(saved is not None and json.loads(saved["presets"][0]["data"]) == config,
          "the data in the state")
    other = Instance(stem + "2", PORT + 6)
    reply = restore(other, WORK / ("%s.json" % stem))
    check(reply.startswith("ok state restored foreground 1"), "state set: %s" % reply)
    same_presets(saved, state_of(other, WORK / ("%s-again.json" % stem)), "%s round trip" % name)
    check((other("lanes list") or "").startswith("lane 1 1 wobble"),
          "the pipe's name from the data: %s" % other("lanes list"))
    after = lfo_of(other, PORT + 7, "wobble", 4.0)
    fb, ab, _ = fit_sine(before)
    fa, aa, _ = fit_sine(after)
    check(abs(fa - fb) < 0.05 and abs(aa - ab) < 0.08, "the same LFO: %.2f Hz %.2f / %.2f Hz %.2f" % (
        fb, ab, fa, aa))
    other.quit()


def test_euclidean(preset):
    name, stem = preset["name"], preset["stem"]
    print("-- %s (%s)" % (name, preset["path"].name))
    eproj = copy_preset(preset["path"], stem)
    eu = Instance(stem, PORT + 5, "--load", eproj)
    check(eu("contexts") == "context 1 1 foreground %s" % name, "loaded: %s" % eu("contexts"))
    for pot, steps in ((1, 12), (2, -20), (3, 30), (7, 15)):
        eu("pot %d %d" % (pot, steps))
    time.sleep(0.5)
    eu("lua 1 %s" % preset["persist"])
    time.sleep(1)
    reply = eu("state get") or ""
    check(reply.startswith("error: state get: the state is ") and "state get FILE" in reply,
          "inline: too large for a datagram: %s" % reply[:90])
    saved = state_of(eu, WORK / ("%s.json" % stem))
    eu("screenshot %s" % (WORK / ("%s-before.png" % stem)))
    eu.quit()
    check(saved is not None and saved["presets"][0]["data"] is not None,
          "the state has %s's data (%d bytes)" % (name, len(json.dumps(saved))))
    other = Instance(stem + "2", PORT + 6)
    reply = restore(other, WORK / ("%s.json" % stem))
    check(reply.startswith("ok state restored foreground 1"), "state set: %s" % reply)
    same_presets(saved, state_of(other, WORK / ("%s-again.json" % stem)), "%s round trip" % name)
    time.sleep(1)
    other("screenshot %s" % (WORK / ("%s-after.png" % stem)))
    other.quit()
    a = anton_png.read(str(WORK / ("%s-before.png" % stem)))
    b = anton_png.read(str(WORK / ("%s-after.png" % stem)))
    count, box = anton_png.compare(a, b, tolerance=8)
    check(count == 0, "the same screen after the restore (%d pixels differ, %s)" % (count, box))


def main():
    if not ANTON.exists():
        print("FAIL engine: no %s" % ANTON)
        return 1
    shutil.rmtree(WORK, ignore_errors=True)
    WORK.mkdir(parents=True)
    try:
        one = test_instance_and_ready()
        test_lanes(one)
        test_state_fixture(one)
        one.quit()
        test_state_pinned()
        test_alsa_name()
        for preset in LFOS:
            if preset["path"].exists():
                test_send_lfo(preset)
        for preset in GRIDS:
            if not preset["path"].exists():
                continue
            if "tsan" in str(ANTON) and preset["path"].suffix == ".eproj":
                # Lua's error() longjmps out of a pcall, which ThreadSanitizer
                # cannot follow ("can't find longjmp buf"); Euclidean does it
                # (STEP GRID does not)
                print("skip: Euclidean under ThreadSanitizer (Lua's longjmp)")
            else:
                test_euclidean(preset)
        if not all(p["path"].exists() for p in LFOS + GRIDS):
            print("SKIP Send LFO and Euclidean 1.2 (LANE LFO and STEP GRID ran): no %s "
                  "(set ANTON_DATA)" % DATA)
    finally:
        for instance in processes:
            instance.quit()
    if failures:
        print("FAIL engine: %d of the checks" % len(failures))
        return 1
    print("PASS engine")
    return 0


if __name__ == "__main__":
    sys.exit(main())
