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
Expectations are retried for up to --timeout seconds (default 3), as the
firmware paints and logs in its own time.

    tools/electra_sim.py [--port N] [--timeout S] SCRIPT.sim
"""
import argparse
import re
import socket
import sys
import time


class Control:
    def __init__(self, port):
        self.address = ("127.0.0.1", port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(2.0)

    def send(self, command):
        self.sock.sendto(command.encode(), self.address)
        reply, _ = self.sock.recvfrom(65536)
        return reply.decode(errors="replace")


def check(control, words, line):
    """None when the expectation holds, else what was found"""
    kind = words[1]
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
            elif words[0] == "expect":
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
