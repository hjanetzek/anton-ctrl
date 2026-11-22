#!/usr/bin/env python3
"""electra_sim.py - plays a *.sim script against the control port of a
running build/electra (PLAN.md 5). Exit status 0 when every expectation
holds.

Lines ("#" starts a comment):
    CMD [ARG...]                  a control-port command; an "error" reply fails
    wait MS                       sleep
    expect pixel X Y RRGGBB [TOL] the panel's pixel, each channel within TOL
    expect log REGEX              a line of the firmware log matches
    expect reply CMD... = REGEX   the reply to a command matches
    send CABLE HEX                MIDI into a cable (port1 port2 ctrl din1 din2
                                  host1[:N] host2[:N]), "vmidi send"; text in
                                  single quotes goes in as its ASCII bytes:
                                  send ctrl F0 00 21 45 01 02 '{"version":2}' F7
    expect CABLE HEX [~ TEXT]     a message the firmware sent on the cable
                                  starts with HEX (spaces optional, ".." any
                                  byte), and its bytes as text contain TEXT;
                                  each message matches once
    expect no CABLE HEX           no such message arrived (checked at once)
    expect count CABLE MIN MAX HEX [~ TEXT]
                                  between MIN and MAX such messages arrived
                                  until now (all of them taken)
    expect pipe BANK SLOT NAME [MIN MAX]
                                  a data pipe sample came ("pipe watch on":
                                  "pipe sample ..." datagrams), its value
                                  between MIN and MAX; all such are taken
    expect screenshot NAME [TOL]  the panel matches tests/fixtures/screens/NAME.png,
                                  each channel within TOL (default 0), leaving
                                  out the status line's MIDI activity labels and
                                  the memory gauge, which vary between runs; the
                                  screenshot is kept as tests/build/NAME.png.
                                  SIM_UPDATE=1 writes the fixture instead
The script starts with "vmidi log on": what the firmware sends comes back
as "vmidi CABLE HEX" datagrams, collected between the replies.
Expectations are retried for up to --timeout seconds (default 3), as the
firmware paints and logs in its own time.

    tools/electra_sim.py [--port N] [--timeout S] SCRIPT.sim
"""
import argparse
import os
import re
import shutil
import socket
import sys

sys.dont_write_bytecode = True  # no __pycache__ in the repository or the submodule
import time
from pathlib import Path


REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))
import electra_png  # noqa: E402

# what varies between two runs on the same screen: the status line's MIDI
# activity labels (lit for a moment by any traffic) and the memory gauge at
# the left of the status bar (it follows the RAM model)
SCREENSHOT_IGNORE = ((0, 0, 1024, 25), (20, 568, 100, 590))

CABLES = ("port1", "port2", "ctrl", "din1", "din2", "host1", "host2") + tuple(
    "host%d:%d" % (h, c) for h in (1, 2) for c in range(2, 17))


class Control:
    def __init__(self, port):
        self.address = ("127.0.0.1", port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(2.0)
        self.midi = []  # (cable, [bytes]) the firmware sent, not matched yet
        self.pipes = []  # (bank, slot, name, value) pipe samples, not matched yet

    def send(self, command):
        self.sock.sendto(command.encode(), self.address)
        while True:
            reply, _ = self.sock.recvfrom(65536)
            text = reply.decode(errors="replace")
            if text.startswith("vmidi "):
                words = text.split()
                data = [int(w, 16) for w in words[2:] if w != "..."]
                self.midi.append((words[1], data))
                continue
            if text.startswith("pipe sample "):
                words = text.split()
                self.pipes.append((int(words[2]), int(words[3]), words[4], float(words[5])))
                continue
            return text


def parse_hex(text):
    text = text.replace(" ", "")
    return [None if text[i:i + 2] == ".." else int(text[i:i + 2], 16)
            for i in range(0, len(text), 2)]


def find_midi(control, cable, words, line, consume=True):
    """the index of the first message on the cable that matches, or None"""
    spec = line.split(None, 2 if words[1] != "no" else 3)[-1]
    text = None
    if " ~ " in spec:
        spec, text = spec.split(" ~ ", 1)
    prefix = parse_hex(spec)
    for i, (c, data) in enumerate(control.midi):
        if c != cable or len(data) < len(prefix):
            continue
        if any(p is not None and p != d for p, d in zip(prefix, data)):
            continue
        if text is not None and text not in bytes(b for b in data if b < 0x80).decode("ascii", "replace"):
            continue
        if consume:
            del control.midi[i]
        return i
    return None


def check(control, words, line):
    """None when the expectation holds, else what was found"""
    kind = words[1]
    if kind in CABLES:
        control.send("ping")  # collects what arrived meanwhile
        if find_midi(control, kind, words, line) is not None:
            return None
        seen = [" ".join("%02X" % b for b in d[:12]) for c, d in control.midi if c == kind]
        return "not among %d: %s" % (len(seen), "; ".join(seen[-3:]))
    if kind == "count":
        # expect count CABLE MIN MAX HEX [~ TEXT]: as many such messages as
        # arrived until now, between MIN and MAX; all of them are taken
        cable, low, high = words[2], int(words[3]), int(words[4])
        rest = line.split(None, 5)[5]
        control.send("ping")
        n = 0
        while find_midi(control, cable, ["expect", cable], "expect %s %s" % (cable, rest)) is not None:
            n += 1
        return None if low <= n <= high else "%d of them" % n
    if kind == "no":
        control.send("ping")
        found = find_midi(control, words[2], words, line, consume=False)
        return None if found is None else "it arrived"
    if kind == "pipe":
        bank, slot, name = int(words[2]), int(words[3]), words[4]
        low = float(words[5]) if len(words) > 5 else float("-inf")
        high = float(words[6]) if len(words) > 6 else float("inf")
        control.send("ping")
        matching = [p for p in control.pipes if p[:3] == (bank, slot, name)]
        control.pipes = [p for p in control.pipes if p[:3] != (bank, slot, name)]
        if any(low <= p[3] <= high for p in matching):
            return None
        return "%d samples: %s" % (len(matching), " ".join("%g" % p[3] for p in matching[-5:]))
    if kind == "pixel":
        x, y, want = int(words[2]), int(words[3]), words[4]
        tol = int(words[5]) if len(words) > 5 else 0
        got = control.send("pixel %d %d" % (x, y)).strip()
        if not re.fullmatch(r"[0-9A-Fa-f]{6}", got):
            return got
        for i in range(0, 6, 2):
            if abs(int(got[i:i + 2], 16) - int(want[i:i + 2], 16)) > tol:
                return got
        return None
    if kind == "screenshot":
        name = words[2]
        tolerance = int(words[3]) if len(words) > 3 else 0
        shot = REPO / "tests" / "build" / (name + ".png")
        fixture = REPO / "tests" / "fixtures" / "screens" / (name + ".png")
        if not control.send("screenshot %s" % shot).startswith("ok"):
            return "no screenshot"
        if os.environ.get("SIM_UPDATE"):
            fixture.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(shot, fixture)
            return None
        if not fixture.exists():
            return "no fixture %s (SIM_UPDATE=1 writes it)" % fixture
        count, box = electra_png.compare(electra_png.read(shot), electra_png.read(fixture),
                                         tolerance, SCREENSHOT_IGNORE)
        return None if count == 0 else "%d pixels differ in %s" % (count, box)
    if kind == "log":
        pattern = line.split(None, 2)[2]
        found = control.send("logsearch " + pattern)
        return "no match in the log" if found.strip() in ("none", "") or found.startswith("error") else None
    if kind == "reply":
        command, pattern = line.split(None, 2)[2].split(" = ", 1)
        got = control.send(command.strip())
        return None if re.search(pattern.strip(), got) else got.strip()
    return "unknown expectation"


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--port", type=int, default=5000)
    parser.add_argument("--timeout", type=float, default=3.0)
    parser.add_argument("script")
    args = parser.parse_args()

    control = Control(args.port)
    control.send("vmidi log on")
    failed = 0
    for number, raw in enumerate(open(args.script), 1):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        words = line.split()
        where = "%s:%d" % (args.script, number)
        try:
            if words[0] == "wait":
                time.sleep(int(words[1]) / 1000.0)
            elif words[0] == "send":
                rest = raw.split("#", 1)[0].strip().split(None, 2)
                payload = re.sub(r"'([^']*)'",
                                 lambda m: " ".join("%02X" % ord(c) for c in m.group(1)),
                                 rest[2] if len(rest) > 2 else "")
                reply = control.send("vmidi send %s %s" % (rest[1], payload))
                if reply.startswith("error"):
                    print("FAIL %s: %s (%s)" % (where, line, reply.strip()))
                    failed += 1
            elif words[0] == "expect":
                if words[1] == "no":
                    # absence: one look, after a moment for it to arrive
                    time.sleep(0.3)
                    found = check(control, words, line)
                else:
                    deadline = time.time() + args.timeout
                    while True:
                        found = check(control, words, line)
                        if found is None or time.time() > deadline:
                            break
                        time.sleep(0.1)
                if found is None:
                    print("ok   %s: %s" % (where, line))
                else:
                    print("FAIL %s: %s (got: %s)" % (where, line, found))
                    failed += 1
            else:
                reply = control.send(line)
                if reply.startswith("error"):
                    print("FAIL %s: %s (%s)" % (where, line, reply.strip()))
                    failed += 1
        except (socket.timeout, ConnectionError) as e:
            print("FAIL %s: %s (no reply: %s)" % (where, line, e))
            failed += 1
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
