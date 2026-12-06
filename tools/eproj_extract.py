#!/usr/bin/env python3
"""eproj_extract.py - the Lua script of an Electra One editor project (.eproj),
for a card of build/anton (docs/fidelity-findings.md, real-world presets).

An .eproj (schemaVersion 3) is the web editor's project: the controls as
"tiles", one placement of them per device ("layouts": mini, mk2, keyboard),
the devices, and the preset's Lua as one string ("lua"). The mk1 firmware
does not read it. It takes what the editor sends it: the preset JSON for the
mk2 layout (an .epr, version 3: what the editor's "mk2 preset" download is,
byte for byte) and the Lua script as a separate file. This writes the Lua.

    tools/eproj_extract.py PROJECT.eproj [-o OUT.lua] [--ascii]
    tools/eproj_extract.py PROJECT.eproj --epr PRESET.epr --card DIR [--slot N]
        both into a card: ctrlv2/pNNN.epr and pNNN.lua (N 1-72, default 1)

--ascii folds characters outside 7-bit ASCII to "!", as the editor's upload
did with "§" (SysEx carries 7-bit bytes only); written to a card directly,
the UTF-8 text is fine for Lua. Standard library only.
"""
import argparse
import json
import shutil
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("project")
    parser.add_argument("-o", "--output", help="the .lua to write (default: next to the project)")
    parser.add_argument("--ascii", action="store_true",
                        help="fold non-ASCII characters to '!' as the editor's upload does")
    parser.add_argument("--epr", help="the preset JSON for the card (the editor's mk2 download)")
    parser.add_argument("--card", help="a card directory: write ctrlv2/pNNN.epr and .lua")
    parser.add_argument("--slot", type=int, default=1, help="slot 1-72 (bank 1 slot 1 = 1)")
    args = parser.parse_args()

    project = json.loads(Path(args.project).read_text(encoding="utf-8"))
    if project.get("schemaVersion") is None or "lua" not in project:
        print("%s: not an editor project (no schemaVersion and lua)" % args.project, file=sys.stderr)
        return 1
    lua = project.get("lua") or ""
    if args.ascii:
        lua = "".join(c if ord(c) < 128 else "!" for c in lua)
    layouts = [l.get("targetDevice") for l in project.get("layouts", [])]
    print("%s: %r, schemaVersion %s, targetDevice %s, layouts %s, %d tiles, Lua %d characters"
          % (args.project, project.get("name"), project.get("schemaVersion"),
             project.get("targetDevice"), layouts, len(project.get("tiles", [])), len(lua)),
          file=sys.stderr)
    if project.get("routerLua"):
        print("  note: it has a router script (routerLua), which the mk1 firmware has no place for",
              file=sys.stderr)

    if args.card:
        if not args.epr:
            print("--card needs --epr (the preset JSON; the mk1 firmware does not read the "
                  "project's tiles)", file=sys.stderr)
            return 2
        if not 1 <= args.slot <= 72:
            print("--slot is 1-72", file=sys.stderr)
            return 2
        target = Path(args.card) / "ctrlv2"
        target.mkdir(parents=True, exist_ok=True)
        number = "p%03d" % (args.slot - 1)
        shutil.copy(args.epr, target / (number + ".epr"))
        (target / (number + ".lua")).write_text(lua, encoding="utf-8")
        print("  %s/%s.epr, %s.lua" % (target, number, number), file=sys.stderr)
        return 0

    output = Path(args.output) if args.output else Path(args.project).with_suffix(".lua")
    output.write_text(lua, encoding="utf-8")
    print("  %s" % output, file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
