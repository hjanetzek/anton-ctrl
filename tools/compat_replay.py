#!/usr/bin/env python3
"""compat_replay.py - the firmware's compatibility scenarios against the host
build (PLAN.md 6, phase 7).

firmware-mk1/tools/compat records a unit's behavioural trace over a J-Link and
its MIDI with receivemidi, for each stimulus scenario (scenarios.py), and
compares two recordings (electra_compat.py compare). This plays the same
scenarios against build-trace/electra (cmake -DTRACE=ON): the trace comes
from the same firmware code (src/System/Trace.cpp) into a file, the stimuli go
in and the MIDI comes out through the control port's virtual cables, and the
result is written as a recording of the harness's own format, so that its
compare command judges it against the v3.5.4 baselines.

    tools/compat_replay.py [--out DIR] [--compare] [SCENARIO ...]

The card is a fresh one per scenario: the compat preset in bank 1 slot 2
(ctrlv2/p001.epr, where the baselines' unit had it) and the EEPROM's last
active preset pointing at it. A scenario starts with the process, which is
the unit's reset. Stimuli use sendmidi's argument syntax; they are converted
to bytes here. MIDI the firmware sends is written in receivemidi's syntax
(timestamps left out, which the harness strips anyway).
"""
import argparse
import json
import os
import shutil
import socket
import subprocess
import sys

sys.dont_write_bytecode = True  # no __pycache__ in the repository or the submodule
import time
from datetime import datetime, timezone
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
COMPAT = REPO / "firmware-mk1" / "tools" / "compat"
sys.path.insert(0, str(COMPAT))

import scenarios  # noqa: E402  (the firmware's)
import electra_midi  # noqa: E402
import electra_trace  # noqa: E402

PORTS = {electra_midi.PORT_ONE: "port1", electra_midi.PORT_TWO: "port2",
         electra_midi.PORT_CTRL: "ctrl"}
CABLES = {cable: port for port, cable in PORTS.items()}


def sendmidi_bytes(arguments):
    """sendmidi's arguments (the subset the scenarios use) as MIDI bytes"""
    out = []
    channel = 1
    words = list(arguments)
    i = 0
    while i < len(words):
        w = words[i]
        if w == "ch":
            channel = int(words[i + 1])
            i += 2
        elif w == "cc":
            out += [0xB0 | (channel - 1), int(words[i + 1]), int(words[i + 2])]
            i += 3
        elif w == "on":
            out += [0x90 | (channel - 1), int(words[i + 1]), int(words[i + 2])]
            i += 3
        elif w == "off":
            out += [0x80 | (channel - 1), int(words[i + 1]), int(words[i + 2])]
            i += 3
        elif w == "pc":
            out += [0xC0 | (channel - 1), int(words[i + 1])]
            i += 2
        elif w == "pb":
            v = int(words[i + 1])
            out += [0xE0 | (channel - 1), v & 0x7F, (v >> 7) & 0x7F]
            i += 2
        elif w == "syx":
            assert words[i + 1] == "hex"
            data = [int(x, 16) for x in words[i + 2:]]
            out += [0xF0] + data + [0xF7]
            i = len(words)
        else:
            raise ValueError("sendmidi argument not converted: " + w)
    return out


_STATUS = {0x80: "note-off", 0x90: "note-on", 0xA0: "poly-pressure",
           0xB0: "control-change", 0xC0: "program-change",
           0xD0: "channel-pressure", 0xE0: "pitch-bend"}


def receivemidi_line(data):
    """a message as receivemidi prints it (without its timestamp)"""
    if data[0] == 0xF0:
        body = data[1:-1] if data[-1] == 0xF7 else data[1:]
        return "system-exclusive hex " + " ".join("%02X" % b for b in body) + " dec"
    status = data[0] & 0xF0
    channel = (data[0] & 0x0F) + 1
    if status == 0xE0:
        return "channel %2d   pitch-bend %d" % (channel, data[1] | (data[2] << 7))
    name = _STATUS.get(status)
    if name:
        return "channel %2d   %s %s" % (channel, name, " ".join(str(b) for b in data[1:]))
    return "hex " + " ".join("%02X" % b for b in data)


class Control:
    def __init__(self, port):
        self.address = ("127.0.0.1", port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(0.3)
        self.midi = {p: [] for p in PORTS}

    def command(self, text, timeout=2.0):
        self.sock.sendto(text.encode(), self.address)
        deadline = time.time() + timeout
        while time.time() < deadline:
            try:
                reply = self.sock.recvfrom(65536)[0].decode(errors="replace")
            except socket.timeout:
                continue
            if self._collect(reply):
                continue
            return reply
        return None

    def _collect(self, text):
        if not text.startswith("vmidi "):
            return False
        words = text.split()
        if words[1] in CABLES:
            data = [int(w, 16) for w in words[2:] if w != "..."]
            self.midi[CABLES[words[1]]].append(receivemidi_line(data))
        return True

    def drain(self, seconds):
        end = time.time() + seconds
        while time.time() < end:
            try:
                self._collect(self.sock.recvfrom(65536)[0].decode(errors="replace"))
            except socket.timeout:
                pass


# What the baselines' host sent unasked: macOS sends a device inquiry (a
# universal SysEx) to a USB MIDI port when a program opens it, and the
# recording opens all three (receivemidi). --probes replays such probes after
# the boot; which bytes they were is not recorded, see docs/fidelity-findings.md.
PROBES = []


def make_card(card):
    shutil.rmtree(card, ignore_errors=True)
    (card / "ctrlv2").mkdir(parents=True)
    shutil.copy(COMPAT / "presets" / "compat.epr", card / "ctrlv2" / "p001.epr")
    shutil.copy(COMPAT / "presets" / "compat.lua", card / "ctrlv2" / "p001.lua")
    eeprom = bytearray(b"\xff" * 4096)
    eeprom[0x200] = 1  # initialised (RuntimeInfo::setIfNotSet)
    eeprom[0x201] = 1  # the last active preset: bank 1 slot 2
    eeprom[0x202] = 0  # the logger off
    (card.parent / (card.name + ".eeprom")).write_bytes(bytes(eeprom))


def record(scenario, electra, out, port):
    work = out / scenario.name
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    card = work / "card"
    make_card(card)
    trace_file = work / "trace.txt"
    log = open(work / "electra.log", "w")
    process = subprocess.Popen(
        [str(electra), "--headless", "--no-alsa", "--port", str(port),
         "--card", str(card), "--trace", str(trace_file)],
        stdout=log, stderr=subprocess.STDOUT)
    control = Control(port)
    # listening as soon as the control port answers, before the firmware's
    # initialise() has got far: the boot's output is heard
    for _ in range(100):
        if control.command("vmidi log on", timeout=0.1) == "ok":
            break
        time.sleep(0.02)
    control.drain(3.0)  # the boot
    for cable, probe in PROBES:
        control.command("vmidi send %s %s" % (cable, probe))
        control.drain(0.05)
    for step in scenario.steps:
        if step.send:
            data = sendmidi_bytes(step.send)
            control.command("vmidi send %s %s" % (PORTS[step.port],
                                                 " ".join("%02X" % b for b in data)))
        control.drain(step.settle)
    control.drain(scenario.settle)
    control.command("quit")
    process.wait(timeout=10)
    log.close()

    lines = [l.rstrip("\n") for l in open(trace_file) if l.strip()]
    trace = electra_trace.parse("\n".join(lines))
    sequences = [r.sequence for r in trace.records]
    gaps = [(a, b) for a, b in zip(sequences, sequences[1:]) if b != a + 1]
    boot = next((r for r in trace.records if r.category == "BOOT"), None)
    recording = {
        "format": 1,
        "recorded": datetime.now(timezone.utc).isoformat(timespec="seconds"),
        "scenario": scenario.name,
        "scenario_description": scenario.description,
        "firmware": {"version": boot.fields.get("fw", "?") if boot else "?",
                     "application": boot.fields.get("app", "?") if boot else "?"},
        "host": "Linux host build (build-trace/electra, vmidi)",
        "repository_revision": subprocess.run(
            ["git", "-C", str(REPO / "firmware-mk1"), "rev-parse", "--short", "HEAD"],
            capture_output=True, text=True).stdout.strip(),
        "elf": str(electra),
        "trace": lines,
        "midi_out": {p: control.midi[p] for p in PORTS},
        "integrity": {"records": len(lines), "dropped": 0, "gaps": gaps,
                      "malformed": [], "buffer_filled": False, "problems": []},
    }
    path = out / ("host-%s.json" % scenario.name)
    path.write_text(json.dumps(recording, indent=1))
    return path


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--electra", default=str(REPO / "build-trace" / "electra"))
    parser.add_argument("--out", default=str(REPO / "tests" / "build" / "compat"))
    parser.add_argument("--port", type=int, default=5102)
    parser.add_argument("--compare", action="store_true",
                        help="compare each with its baseline (electra_compat.py compare)")
    parser.add_argument("--probes", action="store_true",
                        help="after the boot, a device inquiry into each port, as macOS sends")
    parser.add_argument("scenario", nargs="*")
    args = parser.parse_args()

    if args.probes:
        PROBES.extend([(c, "F0 7E 7F 06 01 F7") for c in ("port1", "port2", "ctrl")])
    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    names = args.scenario or sorted(scenarios.SCENARIOS)
    status = 0
    for name in names:
        path = record(scenarios.get(name), Path(args.electra), out, args.port)
        print("recorded", path)
        baseline = COMPAT / "baseline" / ("v3.5.4-%s.json" % name)
        if args.compare and baseline.exists():
            result = subprocess.run(
                [sys.executable, str(COMPAT / "electra_compat.py"), "compare",
                 str(baseline), str(path), "--limit", "400"],
                capture_output=True, text=True, cwd=str(COMPAT))
            (out / ("compare-%s.txt" % name)).write_text(result.stdout + result.stderr)
            verdict = [l for l in result.stdout.splitlines()[4:] if l.strip()][:1]
            print("  %s: %s" % (name, verdict[0] if verdict else "?"))
            status |= result.returncode
    return status


if __name__ == "__main__":
    sys.exit(main())
