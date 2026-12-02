#!/usr/bin/env python3
"""state_tool.py - the files of an emulator state (the control port's "state
get"/"state set"; README "Running as a zynthian engine").

    tools/state_tool.py restore STATE.json --card DIR [--slot N]
    tools/state_tool.py summary STATE.json

restore: writes each preset of the state into the card - ctrlv2/pNNN.epr, .lua,
.json (the Lua data persist() and persistJson() wrote), .prf (the
performance), each removed when the state has none - and its values to
ctrlv2/host/restore-pNNN.map (the parameter map's state format) for the
firmware to recall at the preset's next load. Prints a line per preset,
"preset SLOT [foreground] [pinned] [suspended]", for build/electra, which
does the rest (state.cpp). Nothing is written when the state does not check.
With --slot N (the zynelectra library's per-source state): only one preset,
the state's foreground one (else its first), into slot N, as the one on
screen and not pinned.

summary: a line per preset: slot, flags, name, sizes; for a person.

Standard library only.
"""
import argparse
import json
import sys
from pathlib import Path

sys.dont_write_bytecode = True


def fail(message):
    print("state: %s" % message, file=sys.stderr)
    return 1


def check(state):
    """The reason the state cannot be restored, or None."""
    if not isinstance(state, dict) or state.get("format") != "electra-state":
        return "not an electra state (format \"electra-state\")"
    if state.get("version") != 1:
        return "version %r, not 1" % state.get("version")
    presets = state.get("presets")
    if not isinstance(presets, list):
        return "no presets array"
    seen = set()
    for preset in presets:
        if not isinstance(preset, dict):
            return "a preset is not an object"
        slot = preset.get("slot")
        if not isinstance(slot, int) or not 1 <= slot <= 72:
            return "slot %r: slots are 1-72" % slot
        if slot in seen:
            return "slot %d twice" % slot
        seen.add(slot)
        epr = preset.get("epr")
        if isinstance(epr, str):
            try:
                epr = json.loads(epr)
            except json.JSONDecodeError as error:
                return "slot %d: the preset is not JSON (%s)" % (slot, error)
        if not isinstance(epr, dict):
            return "slot %d: no preset (epr)" % slot
        for key in ("lua", "data"):
            if preset.get(key) is not None and not isinstance(preset.get(key), str):
                return "slot %d: %s is not text" % (slot, key)
        for key in ("performance", "values"):
            if preset.get(key) is not None and not isinstance(preset.get(key), (dict, str)):
                return "slot %d: %s is not an object" % (slot, key)
    return None


def text_of(value):
    """A file's text from a state value: an object as JSON, a string as it is."""
    if isinstance(value, str):
        return value
    return json.dumps(value, separators=(",", ":"))


def write_or_remove(path, value):
    if value is None:
        if path.exists():
            path.unlink()
    else:
        path.write_text(text_of(value), encoding="utf-8")


def into_slot(state, slot):
    """The state with only its foreground preset (else its first), moved to
    slot and shown."""
    presets = state["presets"]
    if not presets:
        return state
    chosen = next((p for p in presets if p.get("foreground")), presets[0])
    chosen = dict(chosen, slot=slot, foreground=True, pinned=False, suspended=False)
    return dict(state, foreground=slot, presets=[chosen])


def restore(state, card):
    target = Path(card) / "ctrlv2"
    (target / "host").mkdir(parents=True, exist_ok=True)
    lines = []
    for preset in sorted(state["presets"], key=lambda p: p["slot"]):
        number = "p%03d" % (preset["slot"] - 1)
        write_or_remove(target / (number + ".epr"), preset["epr"])
        write_or_remove(target / (number + ".lua"), preset.get("lua"))
        write_or_remove(target / (number + ".json"), preset.get("data"))
        write_or_remove(target / (number + ".prf"), preset.get("performance"))
        write_or_remove(target / "host" / ("restore-%s.map" % number), preset.get("values"))
        flags = [flag for flag in ("foreground", "pinned", "suspended") if preset.get(flag)]
        lines.append(" ".join(["preset", str(preset["slot"])] + flags))
    return lines


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("command", choices=("restore", "summary"))
    parser.add_argument("state")
    parser.add_argument("--card")
    parser.add_argument("--slot", type=int)
    args = parser.parse_args()

    try:
        state = json.loads(Path(args.state).read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as error:
        return fail("%s: %s" % (args.state, error))
    problem = check(state)
    if problem:
        return fail(problem)
    if args.command == "summary":
        for preset in state["presets"]:
            flags = [flag for flag in ("foreground", "pinned", "suspended") if preset.get(flag)]
            values = preset.get("values")
            count = len(values.get("parameters", [])) if isinstance(values, dict) else 0
            print("slot %d %s %r: epr %d bytes, lua %d, data %d, %d values" % (
                preset["slot"], ",".join(flags) or "-", preset.get("name", ""),
                len(text_of(preset["epr"])), len(preset.get("lua") or ""),
                len(preset.get("data") or ""), count))
        return 0
    if not args.card:
        return fail("restore needs --card DIR")
    if args.slot is not None:
        if not 1 <= args.slot <= 72:
            return fail("--slot %d: slots are 1-72" % args.slot)
        state = into_slot(state, args.slot)
    for line in restore(state, args.card):
        print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
