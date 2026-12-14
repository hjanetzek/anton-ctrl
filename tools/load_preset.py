#!/usr/bin/env python3
"""load_preset.py - a preset into a slot of a build/anton card, checked first
(build/anton --load and the control port's "load"; README "Loading presets").

    tools/load_preset.py FILE --card DIR [--slot N] [--lua FILE] [--eeprom PATH]
                         [--layout auto|mk2|mini]

FILE is an .epr (its Lua: --lua, or FILE's sibling .lua of the same stem) or
an .eproj (made into an .epr with tools/eproj_convert.py, its Lua taken from
the project; --layout: which of its layouts, eproj_convert.py's --layout;
nothing for an .epr). The preset must be JSON with a "controls" or "pages" array and
a version 2 or 3; otherwise nothing is written and the exit status is 1 with
the reason on stderr. Slots count 1-72 (bank 1 slot 1 = 1). With --eeprom
the slot becomes the last active preset, the one the firmware boots into.

Prints "slot N bank B" (zero-based bank and slot) on success.
Standard library only.
"""
import argparse
import json
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import eproj_convert  # noqa: E402


def fail(message):
    print("load: %s" % message, file=sys.stderr)
    return 1


def check_preset(preset, name):
    if not isinstance(preset, dict):
        return "%s: not a JSON object" % name
    version = preset.get("version")
    if version not in (2, 3):
        return "%s: version %r, not 2 or 3" % (name, version)
    for key in ("pages", "devices", "controls"):
        if key in preset and not isinstance(preset[key], list):
            return "%s: \"%s\" is not an array" % (name, key)
    if not isinstance(preset.get("controls", []), list):
        return "%s: no controls array" % name
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("file")
    parser.add_argument("--card", required=True)
    parser.add_argument("--slot", type=int, default=1)
    parser.add_argument("--lua")
    parser.add_argument("--eeprom")
    parser.add_argument("--layout", choices=eproj_convert.LAYOUTS, default="auto")
    args = parser.parse_args()

    path = Path(args.file)
    if not path.is_file():
        return fail("%s: no such file" % path)
    if not 1 <= args.slot <= 72:
        return fail("--slot %d: slots are 1-72" % args.slot)
    try:
        document = json.loads(path.read_text(encoding="utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        return fail("%s: not valid JSON (%s)" % (path, error))

    lua = None
    if path.suffix == ".eproj" or (isinstance(document, dict) and "schemaVersion" in document
                                   and "tiles" in document):
        try:
            preset = eproj_convert.convert(document, args.layout)
        except SystemExit as error:
            return fail("%s: %s" % (path, error))
        lua = document.get("lua") or None
    else:
        preset = document
        lua_path = Path(args.lua) if args.lua else path.with_suffix(".lua")
        if args.lua and not lua_path.is_file():
            return fail("%s: no such file" % lua_path)
        if lua_path.is_file():
            lua = lua_path.read_text(encoding="utf-8")
    problem = check_preset(preset, path)
    if problem:
        return fail(problem)

    target = Path(args.card) / "ctrlv2"
    target.mkdir(parents=True, exist_ok=True)
    number = "p%03d" % (args.slot - 1)
    if preset is not document:
        (target / (number + ".epr")).write_text(json.dumps(preset, separators=(",", ":")),
                                                encoding="utf-8")
    else:
        (target / (number + ".epr")).write_bytes(path.read_bytes())
    lua_file = target / (number + ".lua")
    if lua is not None:
        lua_file.write_text(lua, encoding="utf-8")
    elif lua_file.exists():
        lua_file.unlink()  # the slot's old script would run with the new preset

    if args.eeprom:
        eeprom_path = Path(args.eeprom)
        data = bytearray(eeprom_path.read_bytes()) if eeprom_path.is_file() else bytearray()
        if len(data) < 4096:
            data += b"\xff" * (4096 - len(data))
        if data[0x200] != 1:
            data[0x200] = 1     # initialised (RuntimeInfo::setIfNotSet)
            data[0x202] = 0     # the logger off
        data[0x201] = args.slot - 1  # the last active preset
        eeprom_path.write_bytes(bytes(data))

    bank, slot = divmod(args.slot - 1, 12)
    print("slot %d bank %d" % (slot, bank))
    print("load: %s -> %s/%s.epr%s" % (path, target, number, " and .lua" if lua else ""),
          file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
