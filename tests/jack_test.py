#!/usr/bin/env python3
"""jack_test.py - build/anton's JACK MIDI client and JACK transport (--midi
jack, --transport jack; README "Running as a zynthian engine"), against a
running JACK server (jack2 or pipewire-jack) with build/jacktest
(tests/tools/jacktest.c) as the other end and as the timebase master, as
zynseq is.

Checked:
- the ports and their order (the first MIDI output is midi_out, the first
  input Port 1 in: what zynthian's autoconnect connects), the exact client
  name (a second instance with the same name is refused);
- MIDI in: a note into "Port 1 in" reaches the firmware's Port 1;
- the transport: Start, a note on every quarter note of the transport at
  its tempo, phase-locked to the bar (the bar's first beat on the bar,
  every beat at the same latency), Stop, then Song Position and Continue
  where it stopped, in phase again; transport.getTempo()/getBpm() answer
  the transport's tempo; MIDI clock arriving on an input is dropped;
- midi_out carries what the preset sends on Port 1, once.

Uses tests/fixtures/engine/source.{epr,lua}. Skipped (exit 77) without a
JACK server or libjack.

    PORT=5820 tests/jack_test.py
    ANTON=build-tsan/anton tests/jack_test.py      (race reports; looser timing)
"""
import os
import re
import shutil
import socket
import statistics
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
ANTON = Path(os.environ.get("ANTON", REPO / "build" / "anton")).resolve()
PORT = int(os.environ.get("PORT", "5820"))
WORK = Path(os.environ.get("WORK", HERE / "build" / "jack"))
JACKTEST = REPO / "build" / "jacktest"
SLOW = "asan" in str(ANTON) or "tsan" in str(ANTON)
BPM = 100.0

failures = []


def skip(reason):
    print("SKIP jack: %s" % reason)
    sys.exit(77)


def check(condition, message):
    print(("ok   " if condition else "FAIL ") + message)
    if not condition:
        failures.append(message)


def ctl(port, command, timeout=5.0):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(timeout)
    try:
        s.sendto(command.encode(), ("127.0.0.1", port))
        return s.recv(65536).decode(errors="replace")
    except socket.timeout:
        return None
    finally:
        s.close()


def build_jacktest():
    source = HERE / "tools" / "jacktest.c"
    if JACKTEST.exists() and JACKTEST.stat().st_mtime >= source.stat().st_mtime:
        return True
    return subprocess.run(["cc", "-O2", "-o", str(JACKTEST), str(source), "-ljack", "-lm"],
                          stderr=subprocess.DEVNULL).returncode == 0


def start_instance(name, port, *extra, log=None):
    directory = WORK / (log or name)
    process = subprocess.Popen(
        [str(ANTON), "--instance", str(directory), "--port", str(port), "--midi", "jack",
         "--client-name", name, "--midi-trace", "--load",
         str(REPO / "tests/fixtures/engine/source.epr"), *extra],
        stdout=subprocess.PIPE, stderr=open(WORK / ((log or name) + ".log"), "w"), text=True)
    return process


def wait_ready(process, timeout):
    """The ready line, or None."""
    import select
    end = time.time() + timeout
    while time.time() < end:
        ready, _, _ = select.select([process.stdout], [], [], 0.2)
        if ready:
            line = process.stdout.readline()
            if line.startswith("ready "):
                return line.strip()
            if not line:
                return None
    return None


def run_jacktest(target, *args):
    result = subprocess.run([str(JACKTEST), target, *args], capture_output=True, text=True)
    return result.returncode, result.stdout, result.stderr


def parse(output):
    rate = period = None
    events, actions = [], []
    for line in output.splitlines():
        words = line.split()
        if words[0] == "rate":
            rate, period = int(words[1]), int(words[3])
        elif words[0] == "ev":
            events.append((int(words[1]), int(words[2]), int(words[3]),
                           [int(w, 16) for w in words[4:]]))
        elif words[0] == "act":
            actions.append((int(words[1]), words[2]))
    return rate, period, events, actions


def main():
    if not ANTON.exists():
        print("FAIL jack: no %s" % ANTON)
        return 1
    if not shutil.which("cc") or not build_jacktest():
        skip("cannot build build/jacktest (needs cc and libjack)")
    help_text = subprocess.run([str(ANTON), "--help"], capture_output=True, text=True).stderr
    if "--midi alsa|jack|none" not in help_text:
        skip("build/anton without --midi")
    shutil.rmtree(WORK, ignore_errors=True)
    WORK.mkdir(parents=True)
    name = "m3jack_%d" % os.getpid()
    process = start_instance(name, PORT)
    try:
        ready = wait_ready(process, 60 if SLOW else 20)
        if ready is None:
            log = (WORK / (name + ".log")).read_text()
            if "no JACK server" in log:
                skip("no JACK server (jackd or pipewire-jack)")
            print("FAIL jack: no ready line; %s" % log[-500:])
            return 1
        check(re.match(r"ready port=%d midi=jack transport=jack pid=\d+ client=%s$" % (PORT, name),
                       ready) is not None, "ready line: %s" % ready)

        # the ports, in JACK's order
        code, out, _ = run_jacktest(name, "--list")
        if code == 3:
            skip("no JACK server for build/jacktest")
        ports = out.split("\n")
        outs = [line[4:] for line in ports if line.startswith("out ")]
        ins = [line[3:] for line in ports if line.startswith("in ")]
        check(outs[:1] == ["%s:midi_out" % name], "first output midi_out: %s" % outs[:1])
        check(ins[:1] == ["%s:Port 1 in" % name], "first input Port 1 in: %s" % ins[:1])
        check(sorted(outs) == sorted("%s:%s" % (name, p) for p in
                                     ("midi_out", "Port 1 out", "Port 2 out", "CTRL out",
                                      "MIDI 1 out", "MIDI 2 out", "usbhost1", "usbhost2")),
              "outputs (M3's, then the USB HOST ports, API 10): %s" % outs)
        check(sorted(ins) == sorted("%s:%s" % (name, p) for p in
                                    ("Port 1 in", "Port 2 in", "CTRL in", "MIDI 1 in",
                                     "MIDI 2 in")), "inputs: %s" % ins)

        # the name is exact: a second one is refused
        second = start_instance(name, PORT + 1, log="second")
        code = second.wait(timeout=60)
        check(code != 0, "a second client named %s is refused (exit %s)" % (name, code))

        # incoming MIDI clock is dropped (the transport is JACK's)
        ctl(PORT, "vmidi send din1 F8")
        ctl(PORT, "vmidi send port1 FA")

        # the transport, with jacktest as the timebase master at BPM
        code, out, err = run_jacktest(
            name, "--master", str(BPM), "--seconds", "9.5",
            "0.3:locate=0", "1:start", "2.5:note=61", "5:stop", "6:start", "8.5:stop")
        check(code == 0, "jacktest ran (%s)" % err.strip())
        rate, period, events, actions = parse(out)
        print("     rate %s period %s, %d events" % (rate, period, len(events)))
        notes = [(e[0], e[1], e[2], e[3][1]) for e in events if e[3][0] == 0x90]
        starts = [n for n in notes if n[3] == 100]
        stops = [n for n in notes if n[3] == 101]
        continues = [n for n in notes if n[3] == 102]
        check(len(starts) == 1, "one Start (note 100): %d" % len(starts))
        check(len(stops) == 2, "two Stops (note 101): %d" % len(stops))
        check(len(continues) == 1, "one Continue (note 102): %d" % len(continues))

        beat = rate * 60.0 / BPM  # frames a quarter note
        beats = [n for n in notes if n[3] in (60, 72)]
        # each beat note against the transport's grid
        offsets = []
        bars_ok = True
        for frame, transport_frame, rolling, number in beats:
            index = round((transport_frame - 2 * period) / beat)
            offsets.append(transport_frame - index * beat)
            if (index % 4 == 0) != (number == 72):
                bars_ok = False
        steady = offsets[2:]  # the first beats of a roll come in a period early on pipewire
        if steady:
            mean = statistics.mean(steady)
            spread = max(steady) - min(steady)
            jitter_max = (12 if SLOW else 4) * rate / 1000
            print("     beats %d: latency %.1f ms, spread %.2f ms" % (
                len(beats), mean * 1000 / rate, spread * 1000 / rate))
            check(len(beats) >= 9, "a note every quarter note while rolling: %d" % len(beats))
            check(spread <= jitter_max + period, "beats phase-locked: spread %.2f ms" % (
                spread * 1000 / rate))
            check(0 <= mean <= 4 * period, "latency within 4 periods: %.1f ms" % (
                mean * 1000 / rate))
        check(bars_ok, "the bar's first beat (note 72) on the bar, the others (60) not")
        # the spacing of consecutive beats in the first roll: the tempo
        first_roll = [b[1] for b in beats if starts and stops and starts[0][0] <= b[0] < stops[0][0]]
        gaps = [b - a for a, b in zip(first_roll[2:], first_roll[3:])]
        if gaps:
            check(all(abs(g - beat) < (6 if SLOW else 2) * rate / 1000 + period for g in gaps),
                  "beats %.0f frames apart (%.0f BPM): %s" % (beat, BPM, gaps[:6]))
        check(not any(b[0] for b in beats if stops and stops[0][0] < b[0] < (
            continues[0][0] if continues else 0)), "no beats while stopped")
        # Song Position before Continue
        spp = [e for e in events if e[3][0] == 0xF2]
        check(len(spp) >= 1, "Song Position sent on Continue: %d" % len(spp))
        # midi_out carries Port 1 only once
        doubled = [a for a, b in zip(notes, notes[1:])
                   if a[3] == b[3] and abs(a[0] - b[0]) < rate / 100]
        check(not doubled, "each note once on midi_out (%d doubled)" % len(doubled))

        # MIDI in: the note jacktest sent into Port 1 in
        time.sleep(0.3)
        log = (WORK / (name + ".log")).read_text()
        check("midi in  port1 jack: 90 3D 64" in log, "a note into Port 1 in reaches Port 1")
        check("midi in  din1 vmidi: F8" not in log and "midi in  port1 vmidi: FA" not in log,
              "MIDI clock arriving on an input is dropped (--transport jack)")
        check("midi in  din1 transport: F8" in log, "the transport's clock comes in on din1")

        # the tempo, while a master runs
        master = subprocess.Popen([str(JACKTEST), name, "--master", "137", "--seconds", "3"],
                                  stdout=subprocess.DEVNULL)
        time.sleep(1.5)
        ctl(PORT, "lua 1 print(\"tempo=\"..transport.getTempo()..\" bpm=\"..tostring(transport.getBpm()))")
        time.sleep(0.3)
        line = ctl(PORT, "logsearch tempo=") or ""
        check("tempo=137.0 bpm=137.0" in line, "getTempo/getBpm follow the transport: %s" % line)
        described = ctl(PORT, "jack") or ""
        check("bpm 137.000" in described, "jack: %s" % described)
        master.wait()
        time.sleep(0.5)
        ctl(PORT, "lua 1 print(\"after=\"..transport.getTempo()..\" bpm=\"..tostring(transport.getBpm()))")
        time.sleep(0.3)
        line = ctl(PORT, "logsearch after=") or ""
        check("after=120.0 bpm=nil" in line, "no master: the preset's own tempo again: %s" % line)
    finally:
        ctl(PORT, "quit")
        try:
            process.wait(timeout=20)
        except subprocess.TimeoutExpired:
            process.kill()
    log = (WORK / (name + ".log")).read_text()
    races = log.count("WARNING: ThreadSanitizer")
    if races:
        check(False, "ThreadSanitizer: %d reports (%s)" % (races, WORK / (name + ".log")))
    if failures:
        print("FAIL jack: %d of the checks" % len(failures))
        return 1
    print("PASS jack")
    return 0


if __name__ == "__main__":
    sys.exit(main())
