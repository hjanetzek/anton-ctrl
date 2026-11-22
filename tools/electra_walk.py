#!/usr/bin/env python3
"""electra_walk.py - every page and control set of a preset, and the detail
view of a few controls, as screenshots, a contact sheet and an index
(PLAN.md 5, phase 7).

    tools/electra_walk.py OUTDIR [--preset NAME ...] [--details N]
    tools/electra_walk.py OUTDIR --gallery --epr tests/fixtures/gallery/gallery-pads.epr ...

For each preset (default: the four compat presets, firmware-mk1/tools/compat/
presets) it starts build/electra headless on a fresh card with that preset in
slot 1 and walks it:

- each page, switched with the SysEx API (09 0A n on the CTRL cable, until the
  firmware NACKs a page), and on each page control sets 1-3 (the left
  buttons);
- the detail view of the first N controls of page 1 (a long touch on the
  control, then a touch outside the detail to close it);
- the page selection window (the right bottom button).

OUTDIR/<preset>/NN-<what>.png are the screenshots, OUTDIR/<preset>-contact.png
the contact sheet (quarter size, in the order of the index), OUTDIR/index.md
the index. Standard library only.
"""
import argparse
import json
import shutil
import socket
import subprocess
import sys

sys.dont_write_bytecode = True  # no __pycache__ in the repository or the submodule
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))
import electra_png  # noqa: E402

PRESETS = REPO / "firmware-mk1" / "tools" / "compat" / "presets"
SCREEN_TOP = 25  # a control's bounds are below the status line at the top


class Control:
    def __init__(self, port):
        self.address = ("127.0.0.1", port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(0.3)
        self.midi = []

    def send(self, text, timeout=3.0):
        self.sock.sendto(text.encode(), self.address)
        deadline = time.time() + timeout
        while time.time() < deadline:
            try:
                reply = self.sock.recvfrom(65536)[0].decode(errors="replace")
            except socket.timeout:
                continue
            if reply.startswith("vmidi "):
                self.midi.append(reply)
                continue
            return reply
        return None

    def wait_midi(self, prefix, seconds=2.0):
        end = time.time() + seconds
        while time.time() < end:
            for i, m in enumerate(self.midi):
                if m.startswith(prefix):
                    del self.midi[i]
                    return m
            self.send("ping")
            time.sleep(0.05)
        return None


def walk(name, out, electra, port, details, epr=None, lua=None, extra=(), hires=0,
         gallery=False):
    work = out / name
    if not (gallery and hires > 2):  # a gallery's second run adds its 3x shots
        shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True, exist_ok=True)
    card = out / (".card-" + name)
    if epr is None:
        subprocess.run([str(REPO / "tools" / "mkcard.sh"), str(card), name],
                       check=True, stdout=subprocess.DEVNULL)
        epr = PRESETS / (name + ".epr")
    else:
        shutil.rmtree(card, ignore_errors=True)
        (card / "ctrlv2").mkdir(parents=True)
        shutil.copy(epr, card / "ctrlv2" / "p000.epr")
        if lua:
            shutil.copy(lua, card / "ctrlv2" / "p000.lua")
    log = open(out / (name + ".log"), "w")
    process = subprocess.Popen([str(electra), "--headless", "--no-alsa", "--port", str(port),
                                "--card", str(card)] + list(extra)
                               + (["--hires", str(hires)] if hires else []),
                               stdout=log, stderr=subprocess.STDOUT)
    c = Control(port)
    for _ in range(100):
        if c.send("ping", timeout=0.1) == "pong":
            break
        time.sleep(0.05)
    c.send("vmidi log on")
    time.sleep(2.5)  # the boot and the preset

    preset = json.loads(Path(epr).read_text(encoding="utf-8"))
    shots = []

    def shot(label, settle=0.6):
        time.sleep(settle)
        n = len(shots) + 1
        path = work / ("%02d-%s.png" % (n, label))
        c.send("screenshot %s" % path)
        if hires:
            c.send("screenshot %s hires" % path.with_name(
                path.stem + ("-hires%d.png" % hires if gallery else "-hires.png")))
        shots.append((path, label))

    page = 0
    while True:
        c.midi.clear()
        c.send("vmidi send ctrl F0 00 21 45 09 0A %02X F7" % page)
        reply = c.wait_midi("vmidi ctrl F0 00 21 45 7E")
        if reply is None or reply.startswith("vmidi ctrl F0 00 21 45 7E 00"):
            break  # NACK: no such page
        for cs, button in enumerate(("leftTop", "leftMiddle", "leftBottom")):
            c.send("button %s" % button)
            shot("page%02d-set%d" % (page + 1, cs + 1))
        page += 1
        if page >= 12:
            break

    if gallery:
        # the detail view of one control of each type, variant and mode, on
        # whichever page and control set it is
        seen = set()
        controls = []
        for k in preset.get("controls", []):
            what = (k.get("type"), k.get("variant"), k.get("mode"))
            # (a control a script hides says so in its name)
            if what not in seen and k.get("bounds") and k.get("visible", True) \
                    and "HIDDEN" not in k.get("name", ""):
                seen.add(what)
                controls.append(k)
    else:
        # the detail view of the first controls of page 1, control set 1
        controls = [k for k in preset.get("controls", [])
                    if k.get("pageId", 1) == 1 and k.get("controlSetId", 1) == 1
                    and k.get("bounds")][:details]
    for k in controls:
        c.send("vmidi send ctrl F0 00 21 45 09 0A %02X F7" % (k.get("pageId", 1) - 1))
        c.send("button %s" % ("leftTop", "leftMiddle", "leftBottom")[k.get("controlSetId", 1) - 1])
        time.sleep(0.5)
        x, y, w, h = k["bounds"]
        c.send("touch %d %d 800" % (x + w // 2, y + SCREEN_TOP + h // 2))
        shot("detail-control%d" % k["id"], settle=1.3)
        c.send("touch 512 10")  # the status line, outside any detail: closes it
        time.sleep(0.6)

    c.send("vmidi send ctrl F0 00 21 45 09 0A 00 F7")
    c.send("button leftTop")
    time.sleep(0.4)  # the set switched before the next button is read
    c.send("button rightBottom")
    shot("page-selection")
    if gallery:
        # from the page selection: the USB host ports (right top), from there
        # the preset selection (right middle), which right middle closes;
        # then the snapshots (right middle of the main window)
        c.send("button rightTop")
        shot("usb-host")
        c.send("button rightMiddle")
        shot("preset-selection", settle=0.8)
        c.send("button rightMiddle")
        time.sleep(1.0)
        c.send("button rightMiddle")
        shot("snapshots", settle=1.2)
        c.send("button rightMiddle")
    else:
        c.send("button rightBottom")

    c.send("quit")
    process.wait(timeout=10)
    log.close()
    shutil.rmtree(card, ignore_errors=True)
    (out / (".card-" + name + ".eeprom")).unlink(missing_ok=True)

    # a gallery's sheets are at half size, to be read
    factor = 2 if gallery else 4
    images = [electra_png.read(p) for p, _ in shots]
    sheet = out / (name + "-contact.png")
    electra_png.write(sheet, electra_png.contact_sheet(images, columns=3, factor=factor))
    if hires:
        images = [electra_png.read(p.with_name(p.stem + ("-hires%d.png" % hires if gallery
                                                         else "-hires.png")))
                  for p, _ in shots]
        electra_png.write(out / (name + "-contact-hires%s.png" % (hires if gallery else "")),
                          electra_png.contact_sheet(images, columns=3, factor=factor * hires))
    return pages_found(shots), shots, sheet


def pages_found(shots):
    return len({label.split("-")[0] for _, label in shots if label.startswith("page") and "-set" in label})


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("outdir")
    parser.add_argument("--preset", action="append",
                        help="a preset of firmware-mk1/tools/compat/presets (repeatable)")
    parser.add_argument("--epr", action="append", default=[],
                        help="a preset file to walk (repeatable), with its Lua as --lua")
    parser.add_argument("--lua", action="append", default=[],
                        help="the Lua of the --epr at the same position ('' for none)")
    parser.add_argument("--option", action="append", default=[],
                        help="an option for build/electra, e.g. --option=--model --option=mk2")
    parser.add_argument("--details", type=int, default=3,
                        help="detail views of the first N controls of page 1 (default 3)")
    parser.add_argument("--hires", type=int, default=0,
                        help="also a hi-res screenshot of each (NN-what-hires.png) at N x, "
                        "and its contact sheet (PRESET-contact-hires.png)")
    parser.add_argument("--gallery", action="store_true",
                        help="a widget gallery (tests/fixtures/gallery): the detail view of one "
                        "control of each type, variant and mode on any page, the USB host, preset "
                        "selection and snapshots windows too, and the walk at 2x and at 3x: "
                        "PRESET-contact.png, -contact-hires2.png, -contact-hires3.png, at half size")
    parser.add_argument("--electra", default=str(REPO / "build" / "electra"))
    parser.add_argument("--port", type=int, default=5103)
    args = parser.parse_args()

    out = Path(args.outdir).resolve()
    out.mkdir(parents=True, exist_ok=True)
    jobs = [(n, None, None) for n in (args.preset or ([] if args.epr else
            ["compat", "stress-mixed", "stress-max", "stress-sysex"]))]
    for i, epr in enumerate(args.epr):
        lua = args.lua[i] if i < len(args.lua) and args.lua[i] else None
        if lua is None and args.gallery and Path(epr).with_suffix(".lua").is_file():
            lua = str(Path(epr).with_suffix(".lua"))  # a gallery's own Lua
        jobs.append((Path(epr).stem.replace(" ", "-"), epr, lua))
    index = ["# Walk", "", "build/electra, %s." % time.strftime("%Y-%m-%d"), ""]
    for name, epr, lua in jobs:
        for hires in ((2, 3) if args.gallery else (args.hires,)):
            pages, shots, sheet = walk(name, out, Path(args.electra), args.port, args.details,
                                       epr, lua, args.option, hires, args.gallery)
        print("%s: %d pages, %d screenshots, %s" % (name, pages, len(shots), sheet))
        index += ["## %s" % name, "", "%d pages. Contact sheet: [%s](%s), left to right:" %
                  (pages, sheet.name, sheet.name), ""]
        index += ["%d. [%s](%s/%s)" % (n + 1, label, name, path.name)
                  for n, (path, label) in enumerate(shots)]
        index.append("")
    (out / "index.md").write_text("\n".join(index))
    return 0


if __name__ == "__main__":
    sys.exit(main())
