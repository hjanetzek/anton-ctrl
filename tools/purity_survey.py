#!/usr/bin/env python3
"""purity_survey.py - the paint purity survey (include/zynelectra.h "Paint
purity", docs/zynthian-inprocess-plan.md): each preset run in build/electra
headless (the firmware's screen: every visible control paints when the
screen needs it), paged through every page, its Custom controls touched,
knobs turned, then left running a few seconds, all along with MIDI clock
(Start and 24 pulses a quarter at 120 BPM on MIDI IO 1 and Port 1) and a
chord held every other quarter note; the paint purity
check's counts (the control port's "purity") and its warning lines.

    tools/purity_survey.py [--electra build/electra] [--port 5390]
                           [--seconds 5] [--json OUT] PRESET...
"""
import argparse
import json
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
# the firmware's window starts 25 pixels down the screen (the status bar)
WINDOW_Y = 25


class Control:
    def __init__(self, port):
        self.port = port
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(3)

    def send(self, command):
        self.sock.sendto(command.encode(), ("127.0.0.1", self.port))
        while True:
            reply, _ = self.sock.recvfrom(65536)
            text = reply.decode(errors="replace")
            if not text.startswith("vmidi "):
                return text


def clock(port, stop):
    """MIDI Start, then clock at 120 BPM, on MIDI IO 1 and Port 1, and a
    chord (C E G, channel 1) held for each other quarter note."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    for cable in ("din1", "port1"):
        sock.sendto(("vmidi send %s FA" % cable).encode(), ("127.0.0.1", port))
    period = 60.0 / 120 / 24
    due = time.time()
    pulse = 0
    while not stop:
        for cable in ("din1", "port1"):
            sock.sendto(("vmidi send %s F8" % cable).encode(), ("127.0.0.1", port))
            if pulse % 24 == 0:
                velocity = 100 if pulse % 48 == 0 else 0
                for note in (60, 64, 67):
                    sock.sendto(("vmidi send %s 90 %02X %02X" % (cable, note, velocity)).encode(),
                                ("127.0.0.1", port))
        pulse += 1
        due += period
        time.sleep(max(0, due - time.time()))
    for cable in ("din1", "port1"):
        sock.sendto(("vmidi send %s FC" % cable).encode(), ("127.0.0.1", port))


def survey(electra, preset, port, seconds, work):
    card = work / "card"
    log = work / "electra.log"
    process = subprocess.Popen([str(electra), "--headless", "--no-alsa", "--port", str(port),
                                "--card", str(card), "--load", str(preset),
                                "--paint-purity", "warn"],
                               stdout=subprocess.DEVNULL, stderr=open(log, "w"))
    control = Control(port)
    for _ in range(100):
        try:
            if control.send("ping") == "pong":
                break
        except socket.timeout:
            pass
        time.sleep(0.1)
    time.sleep(1.5)
    epr = json.loads((card / "ctrlv2" / "p000.epr").read_text())
    pages = [page["id"] for page in epr.get("pages", [])]
    controls = epr.get("controls", [])
    stop = []
    ticker = threading.Thread(target=clock, args=(port, stop))
    ticker.start()
    steps = []
    try:
        for page in pages:
            control.send("lua 1 pages.display(%d)" % page)
            time.sleep(0.6)
            customs = [c for c in controls if c.get("pageId") == page
                       and c.get("type") == "custom" and c.get("visible", True)]
            for c in customs:
                x, y, w, h = c["bounds"]
                control.send("touch %d %d" % (x + w // 2, y + h // 2 + WINDOW_Y))
                time.sleep(0.25)
                control.send("touch %d %d" % (x + w // 4, y + h // 4 + WINDOW_Y))
                time.sleep(0.25)
            for pot in range(1, 13):
                control.send("pot %d 4" % pot)
                control.send("pot %d -2" % pot)
            time.sleep(0.6)
            steps.append((page, len(customs)))
        # the first page again, then left running
        if pages:
            control.send("lua 1 pages.display(%d)" % pages[0])
        time.sleep(seconds)
    finally:
        stop.append(True)
        ticker.join()
    time.sleep(0.3)
    result = json.loads(control.send("purity"))
    control.send("quit")
    process.wait(timeout=10)
    lines = [line.rstrip() for line in log.read_text(errors="replace").splitlines()
             if "paint purity:" in line]
    lua = (card / "ctrlv2" / "p000.lua")
    return {"preset": preset.name, "pages": steps, "purity": result, "lines": lines,
            "lua": str(lua) if lua.exists() else None}


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--electra", default=str(REPO / "build" / "electra"))
    parser.add_argument("--port", type=int, default=5390)
    parser.add_argument("--seconds", type=float, default=5)
    parser.add_argument("--json", help="the results as JSON")
    parser.add_argument("--keep", help="keep each preset's card and log under this directory")
    parser.add_argument("presets", nargs="+")
    args = parser.parse_args()
    results = []
    for preset in args.presets:
        base = Path(args.keep) if args.keep else Path(tempfile.mkdtemp(prefix="purity-"))
        work = base / Path(preset).stem.replace(" ", "_")
        work.mkdir(parents=True, exist_ok=True)
        r = survey(Path(args.electra), Path(preset), args.port, args.seconds, work)
        results.append(r)
        p = r["purity"]
        print("== %s: %d impure calls in %d paints, pages (id, custom controls) %s"
              % (r["preset"], p["total"], p["paints"], r["pages"]))
        print("   painted: %s" % " ".join("%d:%d" % (e["control"], e["paints"])
                                          for e in p["painted"]))
        for entry in p["byControl"]:
            print("   control %d %s x%d at %s" % (entry["control"], entry["api"], entry["count"],
                                                   entry["where"]))
        for line in r["lines"]:
            print("   | " + line)
    if args.json:
        Path(args.json).write_text(json.dumps(results, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
