#!/usr/bin/env python3
"""lv2plugin_test.py - anton.lv2, the LV2 plugin (plugins/lv2,
docs/lv2-plugin-plan.md P1).

Without JACK (CI, the development machine):
- build/lv2_harness on the bundle (plugins/lv2/test_harness.c: the plugin
  loaded as a host loads it; presets, two instances in one process, the
  grid at several block sizes, the state round trip, cleanup);
- lv2lint on the bundle when it is installed (no FAIL; the warnings
  printed);
- the manifest's presets are the shipped ones (presets/*/).

With --jack (a JACK server running: JACK_DEFAULT_SERVER as the other
--jack tests; in a VM, README "A kept VM for JACK work"), at the server's
period, build/jacktest the JACK timebase master at 120 BPM (BBT in whole
ticks, as zynseq) and the reader of the plugin's output:
- jalv: Step Seq and Euclid Drums, each in a jalv of its own, the preset
  chosen as zynthian does (jalv's "preset URI" command): every note on after
  the roll's first beat within one frame of its place on the grid (an eighth
  of a beat), the first beat's at most a period late (LV2 has no
  "starting" state: the plugin hears of the roll in its first cycle);
- Carla: a project with two instances (Step Seq and Euclid Drums) in one
  process (its JACK client per plugin): both on the grid, two slots of one
  runtime (each instance's anton_stats, ANTON_LV2_STATS).

    tests/lv2plugin_test.py [--build build] [--quick] [--jack]

The measurements (the worst offset from the grid per run) are printed.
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
BPM = 120
GRID = 0.125
failures = []


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message, flush=True)
    if not condition:
        failures.append(message)
    return condition


def lv2_env(build):
    env = dict(os.environ)
    env["LV2_PATH"] = "%s:%s" % (build / "lv2path", env.get("LV2_PATH", "/usr/lib/lv2"))
    return env


def lv2_path(build):
    """a directory with only the bundle in it (build/ has others' files)"""
    path = build / "lv2path"
    path.mkdir(exist_ok=True)
    link = path / "anton.lv2"
    if not link.exists():
        link.symlink_to(build / "anton.lv2")


def test_harness(build, quick):
    print("-- build/lv2_harness: the plugin loaded as a host loads it (no JACK)")
    args = [str(build / "lv2_harness"), str(build / "anton.lv2")] + (["--quick"] if quick else [])
    out = subprocess.run(args, capture_output=True, text=True, timeout=600)
    for line in out.stdout.splitlines():
        if line.startswith(("ok", "FAIL")):
            print("   " + line)
    check(out.returncode == 0, "lv2_harness passed (exit %d)" % out.returncode)


def test_lint(build):
    lint = shutil.which("lv2lint")
    if not lint:
        print("SKIP lv2lint: not installed")
        return
    print("-- lv2lint")
    out = subprocess.run([lint, "-Mpack", "-I", str(build / "lv2path" / "anton.lv2") + "/",
                          "urn:anton:lv2"], capture_output=True, text=True,
                         env=lv2_env(build), timeout=120)
    text = out.stdout + out.stderr
    fails = [l.strip() for l in text.splitlines() if "[FAIL]" in l]
    warns = [l.strip() for l in text.splitlines() if "[WARN]" in l]
    check(not fails, "lv2lint: no FAIL (%s); %d warnings (%s)"
          % ("; ".join(fails) or "none", len(warns), "; ".join(warns)))


def test_manifest(build):
    print("-- the bundle's banks and presets")
    presets = (build / "anton.lv2" / "presets.ttl").read_text()
    shipped = sorted(p for p in (REPO / "presets").glob("*/*.eproj"))
    missing = [p for p in shipped if '"%s/%s"' % (p.parent.name, p.name) not in presets]
    check(not missing and len(shipped) >= 7,
          "every shipped preset is an LV2 preset (%d; missing %s)" % (len(shipped), missing))
    check("pset:Bank" in presets and '"Automation"' in presets and '"Sequencer"' in presets,
          "banks Automation and Sequencer")
    for p in shipped:
        check((build / "anton.lv2" / "presets" / p.parent.name / p.name).exists(),
              "in the bundle: presets/%s/%s" % (p.parent.name, p.name))


# --- JACK ---

def jacktest_build(build):
    exe = build / "jacktest"
    source = HERE / "tools" / "jacktest.c"
    if exe.exists() and exe.stat().st_mtime >= source.stat().st_mtime:
        return exe
    flags = subprocess.run(["pkg-config", "--cflags", "--libs", "jack"], capture_output=True,
                           text=True).stdout.split() or ["-ljack"]
    subprocess.run(["cc", "-O2", "-o", str(exe), str(source)] + flags + ["-lm"], check=True)
    return exe


def jacktest(exe, target, *args, seconds=5.0):
    return subprocess.Popen([str(exe), target, "--seconds", str(seconds), "--wait", "30"]
                            + [str(a) for a in args], stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, text=True)


def events(process):
    out, _ = process.communicate(timeout=180)
    rate, period, evs = 48000, 0, []
    for line in out.splitlines():
        parts = line.split()
        if parts[:1] == ["rate"]:
            rate, period = int(parts[1]), int(parts[3])
        elif parts[:1] == ["ev"]:
            evs.append((int(parts[2]), parts[3] == "1", bytes(int(b, 16) for b in parts[4:])))
    return rate, period, evs


def grid(rate, period, evs, name, label):
    """the note ons while rolling: the first beat's lateness, the rest's
    offsets from the grid (frames)"""
    ons = [tf for tf, rolling, d in evs
           if rolling and len(d) == 3 and d[0] & 0xF0 == 0x90 and d[2] > 0]
    first, offsets = [], []
    for tf in ons:
        beats = tf / rate * BPM / 60.0
        off = tf - round(beats / GRID) * GRID * 60.0 / BPM * rate
        (first if beats < 1.0 else offsets).append(off)
    worst = max((abs(o) for o in offsets), default=99)
    check(len(offsets) >= 10 and worst <= 1.0,
          "%s (%s, period %d): %d note ons after the first beat, each within %.2f frames of "
          "the grid (at most 1)" % (name, label, period, len(offsets), worst))
    check(first and all(-1 <= f <= period + 1 for f in first),
          "%s (%s): the roll's first beat %s frames late (at most a period: no starting state "
          "in LV2)" % (name, label, [round(f) for f in first]))
    return worst, len(offsets)


def stats_of(path):
    out = []
    for f in sorted(Path(path).parent.glob(Path(path).name + ".*")):
        try:
            out.append(json.loads(f.read_text()))
        except (OSError, ValueError):
            pass
    return out


def test_jalv(build, exe, work, quick):
    jalv = shutil.which("jalv")
    if not jalv:
        print("SKIP jalv: not installed")
        return {}
    results = {}
    presets = [("Step Seq", "urn:anton:preset:sequencer:step_seq"),
               ("Euclid Drums", "urn:anton:preset:sequencer:euclid_drums")]
    for name, uri in presets[:1] if quick else presets:
        print("-- jalv: %s, the transport's master build/jacktest" % name)
        client = "antonlv2test"
        stats = work / "jalv-stats"
        env = lv2_env(build)
        env["ANTON_LV2_STATS"] = str(stats)
        process = subprocess.Popen([jalv, "-x", "-n", client, "urn:anton:lv2"],
                                   stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, text=True, env=env)
        try:
            time.sleep(1.0)
            process.stdin.write("preset %s\n" % uri)
            process.stdin.flush()
            master = jacktest(exe, client, "--master", BPM, "--no-input", "--trace",
                              "0.2:locate=0", "2.0:start", seconds=7.0)
            rate, period, evs = events(master)
        finally:
            # SIGTERM with its input still open (jalv 1.10 hangs at an end of
            # input followed by a SIGTERM)
            process.terminate()
            try:
                log, _ = process.communicate(timeout=30)
            except subprocess.TimeoutExpired:
                process.kill()
                log, _ = process.communicate()
                check(False, "jalv ended on SIGTERM within 30 s")
        check("the preset loaded, Sequencer/" in log,
              "jalv's preset command applied the preset (%s)"
              % [l for l in log.splitlines() if "anton: slot" in l])
        results[name] = grid(rate, period, evs, name, "jalv")
        st = stats_of(stats)
        if st:
            jack = st[-1]["jack"]
            print("   anton_stats: placed %d, late %d, dropped %d; hostio %s"
                  % (jack["placed"], jack["placedLate"], jack["placeDropped"],
                     json.dumps(st[-1]["hostio"])))
        for f in Path(stats).parent.glob(stats.name + ".*"):
            f.unlink()
    return results


CARLA_PROJECT = """<?xml version='1.0' encoding='UTF-8'?>
<!DOCTYPE CARLA-PROJECT>
<CARLA-PROJECT VERSION='2.5'>
%s
</CARLA-PROJECT>
"""
CARLA_PLUGIN = """ <Plugin>
  <Info>
   <Type>LV2</Type>
   <Name>%s</Name>
   <URI>urn:anton:lv2</URI>
  </Info>
  <Data>
   <Active>Yes</Active>
   <CustomData>
    <Type>http://lv2plug.in/ns/ext/atom#String</Type>
    <Key>urn:anton:lv2#preset</Key>
    <Value>%s</Value>
   </CustomData>
  </Data>
 </Plugin>
"""


def test_carla(build, exe, work):
    carla = shutil.which("carla")
    if not carla:
        print("SKIP carla: not installed")
        return {}
    print("-- Carla: two instances in one process")
    names = [("antonA", "Step Seq", "Sequencer/Step_Seq.eproj"),
             ("antonB", "Euclid Drums", "Sequencer/Euclid_Drums.eproj")]
    project = work / "two.carxp"
    project.write_text(CARLA_PROJECT % "".join(CARLA_PLUGIN % (c, rel) for c, _, rel in names))
    stats = work / "carla-stats"
    env = lv2_env(build)
    env["ANTON_LV2_STATS"] = str(stats)
    env.setdefault("QT_QPA_PLATFORM", "offscreen")
    process = subprocess.Popen([carla, "--no-gui", str(project)], stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, env=env)
    results = {}
    try:
        master = jacktest(exe, names[0][0], "--from", "events-out", "--master", BPM, "--no-input",
                          "--trace", "3.0:locate=0", "4.0:start", seconds=9.0)
        reader = jacktest(exe, names[1][0], "--from", "events-out", "--no-input", seconds=9.0)
        first = events(master)
        second = events(reader)
    finally:
        process.terminate()
        try:
            process.communicate(timeout=30)
        except subprocess.TimeoutExpired:
            process.kill()
            process.communicate()
    for (client, name, _), (rate, period, evs) in zip(names, (first, second)):
        results[name] = grid(rate, period, evs, name, "Carla, client " + client)
    st = stats_of(stats)
    # the first instance cleaned up saw both sources
    slots = max(([s["slot"] for s in x.get("sources", [])] for x in st), key=len, default=[])
    hostio = st[-1]["hostio"] if st else {}
    check(len(st) == 2 and len(slots) == 2 and hostio.get("joined", 0) > 100,
          "one process, one runtime: %d instances' stats, the shared cycle joined %s times "
          "(slots of the sources: %s)" % (len(st), hostio.get("joined"), slots))
    for f in Path(stats).parent.glob(stats.name + ".*"):
        f.unlink()
    return results


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", default=str(REPO / "build"))
    parser.add_argument("--quick", action="store_true")
    parser.add_argument("--jack", action="store_true")
    args = parser.parse_args()
    build = Path(args.build).resolve()
    if not (build / "anton.lv2" / "anton.so").exists():
        print("SKIP: no %s/anton.lv2 (LV2 headers missing at the build?)" % build)
        return 0
    lv2_path(build)
    test_manifest(build)
    test_lint(build)
    if not args.jack:
        test_harness(build, args.quick)
    else:
        exe = jacktest_build(build)
        work = Path(tempfile.mkdtemp(prefix="lv2plugin_test."))
        results = {}
        results.update({("jalv", k): v for k, v in test_jalv(build, exe, work, args.quick).items()})
        results.update({("Carla", k): v for k, v in test_carla(build, exe, work).items()})
        print("-- the worst offset from the grid (frames) after the first beat")
        for (host, name), (worst, count) in sorted(results.items()):
            print("   %-6s %-13s %3d notes, worst %.2f" % (host, name, count, worst))
    if failures:
        print("%d FAILED" % len(failures))
        return 1
    print("all passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
