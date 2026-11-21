#!/usr/bin/env python3
"""lua_api_check.py - which Lua API calls of preset scripts the mk1 firmware lacks.

Reads the firmware's registration tables (luaL_Reg arrays in src/Lua and
apps/controller/src/Lua), maps each binding file to its module or object
(luaTimer -> timer, luaValue -> ControlValue, ...), then scans the given Lua
scripts (or .eproj projects, whose "lua" key holds the script) for
`module.function(` and `:method(` calls and lists those the firmware does not
register.

Static and heuristic: a method is "known" if any object binding registers that
name; calls on the script's own tables (`M.foo(`) are ignored unless M is a
firmware module name; the script's own functions with method syntax may be
listed as missing methods (check the count column against the script).

usage: tools/lua_api_check.py SCRIPT.lua|PROJECT.eproj ... [--firmware DIR] [--markdown]
"""

import argparse
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))

# binding file stem -> (module name, object name)
FILES = {
    "luaMidi": ("midi", None),
    "luaTransport": ("transport", None),
    "luaTimer": ("timer", None),
    "luaController": ("controller", None),
    "luaLogger": ("logger", None),
    "luaBytes": ("bytes", None),
    "luaWindow": ("window", "Component"),
    "luaGraphics": ("graphics", None),
    "luaSysexBlock": (None, "SysexBlock"),
    "luaParameterMap": ("parameterMap", None),
    "luaPreset": ("preset", None),
    "luaPatch": ("patch", None),
    "luaPage": ("pages", "Page"),
    "luaControl": ("controls", "Control"),
    "luaGroup": ("groups", "Group"),
    "luaDevice": ("devices", "Device"),
    "luaOverlay": ("overlays", "Overlay"),
    "luaEvents": ("events", None),
    "luaCommands": ("commands", None),
    "luaInfo": ("info", None),
    "luaSchedule": ("schedule", None),
    "luaHelpers": ("helpers", None),
    "luaValue": (None, "ControlValue"),
    "luaMessage": (None, "Message"),
}

# modules the mk2 has that the mk1 firmware does not register at all
MK2_MODULES = ["snapshots", "pipe", "dmx", "osc", "midici", "capture"]

REG = re.compile(r'\{\s*"([A-Za-z_][A-Za-z0-9_]*)"\s*,\s*[A-Za-z_][A-Za-z0-9_:]*\s*\}')
CALL = re.compile(r'(?<!function )\b([A-Za-z_][A-Za-z0-9_]*)\.([A-Za-z_][A-Za-z0-9_]*)\s*\(')
METHOD = re.compile(r':([A-Za-z_][A-Za-z0-9_]*)\s*\(')
DEF = re.compile(r'function\s+[A-Za-z_][A-Za-z0-9_.]*[:.]([A-Za-z_][A-Za-z0-9_]*)\s*\(')
COMMENT = re.compile(r'--\[(=*)\[.*?\]\1\]|--[^\n]*', re.S)
STRING = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|\[(=*)\[.*?\]\1\]', re.S)


def registered(firmware):
    modules, objects = {}, {}
    for root in ("src/Lua", "apps/controller/src/Lua"):
        d = os.path.join(firmware, root)
        for name in sorted(os.listdir(d)):
            stem, ext = os.path.splitext(name)
            if ext not in (".cpp", ".h") or stem not in FILES:
                continue
            with open(os.path.join(d, name), encoding="utf-8", errors="replace") as f:
                names = set(REG.findall(f.read()))
            module, obj = FILES[stem]
            if module:
                modules.setdefault(module, set()).update(names)
            if obj:
                objects.setdefault(obj, set()).update(names)
    return modules, objects


def script_text(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        text = f.read()
    if path.endswith(".eproj"):
        text = json.loads(text).get("lua") or ""
    return text


def check(path, modules, objects):
    code = STRING.sub('""', COMMENT.sub("", script_text(path)))
    own = set(DEF.findall(code))
    methods_known = set().union(*objects.values())
    missing = {}
    for mod, fn in CALL.findall(code):
        if re.match(r"on[A-Z]", fn):
            continue        # a callback the script defines (and may call itself)
        if mod in modules and fn not in modules[mod]:
            missing.setdefault(("%s.%s" % (mod, fn)), 0)
            missing["%s.%s" % (mod, fn)] += 1
        elif mod in MK2_MODULES:
            missing.setdefault("%s.%s" % (mod, fn), 0)
            missing["%s.%s" % (mod, fn)] += 1
    for fn in METHOD.findall(code):
        if fn not in methods_known and fn not in own and not hasattr(str, fn) \
                and fn not in ("format", "gsub", "match", "gmatch", "find", "sub", "byte",
                               "len", "rep", "upper", "lower", "reverse", "char"):
            missing.setdefault(":" + fn, 0)
            missing[":" + fn] += 1
    return missing


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("scripts", nargs="+")
    ap.add_argument("--firmware", default=os.path.join(HERE, "..", "firmware-mk1"))
    ap.add_argument("--markdown", action="store_true")
    a = ap.parse_args()
    modules, objects = registered(a.firmware)
    for path in a.scripts:
        missing = check(path, modules, objects)
        name = os.path.basename(path)
        if a.markdown:
            print("\n### %s\n\n| Call | Uses |\n| --- | --- |" % name)
            for k in sorted(missing):
                print("| `%s` | %d |" % (k, missing[k]))
        else:
            print("== %s: %d missing" % (name, len(missing)))
            for k in sorted(missing):
                print("  %-40s %d" % (k, missing[k]))


if __name__ == "__main__":
    sys.exit(main())
