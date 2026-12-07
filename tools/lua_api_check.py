#!/usr/bin/env python3
"""lua_api_check.py - which Lua API calls of preset scripts the mk1 firmware lacks.

Reads the firmware's registration tables (luaL_Reg arrays in src/Lua and
apps/controller/src/Lua), maps each binding file to its module or object
(luaTimer -> timer, luaValue -> ControlValue, ...), then scans the given Lua
scripts (or .eproj projects, whose "lua" key holds the script) for
`module.function(` and `:method(` calls and lists those the firmware does not
register. Also: the mk2 shims (luaMk2.cpp: modules registered by table name,
stub modules marked "(stub)"), the lazy globals (constants, modules, global
functions such as persist), and constants in capitals that a script uses but
neither defines nor finds registered.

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
    "luaModulation": ("modulation", "Modulation"),
}

# modules the mk2 has; those the firmware does not register at all are missing
MK2_MODULES = ["snapshots", "pipe", "dmx", "osc", "midici", "capture", "json"]
# the mk2's global functions (persist/recall: one file per preset slot)
MK2_GLOBAL_FUNCTIONS = ["persist", "recall", "persistJson", "recallJson"]
# Lua's own globals, and names a script may use in capitals without defining
LUA_GLOBALS = {"_G", "_ENV", "_VERSION"}

LAZY = re.compile(r'LuaLazyGlobal::(constant|module|type)\(\s*"([A-Za-z_][A-Za-z0-9_]*)"')
REG_TABLE = re.compile(r'luaL_Reg\s+([A-Za-z_][A-Za-z0-9_]*)_functions\s*\[\s*\]\s*=\s*\{(.*?)\};', re.S)
STUB = re.compile(r'int\s+luaopen_([A-Za-z_][A-Za-z0-9_]*)\s*\(lua_State \*L\)\s*\{(?:(?!\n\}).)*?stubModule', re.S)
CAPS = re.compile(r'(?<![.:\w])([A-Z][A-Z0-9_]{1,})\b')
GLOBAL_CALL = re.compile(r'(?<![.:\w])([A-Za-z_][A-Za-z0-9_]*)\s*\(')

REG = re.compile(r'\{\s*"([A-Za-z_][A-Za-z0-9_]*)"\s*,\s*[A-Za-z_][A-Za-z0-9_:]*\s*\}')
CALL = re.compile(r'(?<!function )\b([A-Za-z_][A-Za-z0-9_]*)\.([A-Za-z_][A-Za-z0-9_]*)\s*\(')
# a module function passed to pcall: pcall(pipe.subscribe, ...)
PCALL = re.compile(r'\bpcall\s*\(\s*([A-Za-z_][A-Za-z0-9_]*)\.([A-Za-z_][A-Za-z0-9_]*)\s*[,)]')
METHOD = re.compile(r':([A-Za-z_][A-Za-z0-9_]*)\s*\(')
DEF = re.compile(r'function\s+[A-Za-z_][A-Za-z0-9_.]*[:.]([A-Za-z_][A-Za-z0-9_]*)\s*\(')
COMMENT = re.compile(r'--\[(=*)\[.*?\]\1\]|--[^\n]*', re.S)
STRING = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|\[(=*)\[.*?\]\1\]', re.S)


def registered(firmware):
    """The modules' and objects' function names, the lazy globals (constants,
    modules, types, global functions), and the stub modules (any call
    answers, nothing happens)."""
    modules, objects, lazy, stubs = {}, {}, set(), set()
    for root in ("src/Lua", "apps/controller/src/Lua"):
        d = os.path.join(firmware, root)
        for name in sorted(os.listdir(d)):
            if not name.endswith((".cpp", ".h")):
                continue
            with open(os.path.join(d, name), encoding="utf-8", errors="replace") as f:
                text = f.read()
            lazy.update(n for _, n in LAZY.findall(text))
            if os.path.splitext(name)[0] in ("luaMk2", "luaPipe"):
                # the mk2 shims (and luaPipe.cpp): whole modules in one file, by table name
                for table, body in REG_TABLE.findall(text):
                    if table in MK2_MODULES:
                        modules.setdefault(table, set()).update(REG.findall(body))
                stubs.update(STUB.findall(text))
    m, o = registered_tables(firmware)
    for k, v in m.items():
        modules.setdefault(k, set()).update(v)
    objects.update(o)
    return modules, objects, lazy, stubs


def registered_tables(firmware):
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


TOKEN = re.compile(STRING.pattern.replace("(=*)", "(?P<s>=*)").replace("\\1", "(?P=s)") + "|" +
                   COMMENT.pattern.replace("(=*)", "(?P<c>=*)").replace("\\1", "(?P=c)"), re.S)


def strip(text):
    """Strings to "" and comments away, in one pass (a "--" inside a string
    is not a comment, a quote inside a comment is not a string)."""
    return TOKEN.sub(lambda m: "" if m.group(0).startswith("--") else '""', text)


def script_text(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        text = f.read()
    if path.endswith(".eproj"):
        text = json.loads(text).get("lua") or ""
    return text


def check(path, modules, objects, lazy=(), stubs=()):
    code = strip(script_text(path))
    own = set(DEF.findall(code))
    methods_known = set().union(*objects.values())
    missing = {}

    def count(key):
        missing[key] = missing.get(key, 0) + 1

    for mod, fn in CALL.findall(code) + PCALL.findall(code):
        if re.match(r"on[A-Z]", fn):
            continue        # a callback the script defines (and may call itself)
        if mod in stubs:
            count("%s.%s (stub)" % (mod, fn))
        elif mod in modules and fn not in modules[mod]:
            count("%s.%s" % (mod, fn))
        elif mod in MK2_MODULES and mod not in modules:
            count("%s.%s" % (mod, fn))
    # the mk2's global functions, called bare
    defined = set(re.findall(r'function\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(', code))
    defined |= set(re.findall(r'local\s+function\s+([A-Za-z_][A-Za-z0-9_]*)', code))
    for fn in GLOBAL_CALL.findall(code):
        if fn in MK2_GLOBAL_FUNCTIONS and fn not in lazy and fn not in defined:
            count(fn + "()")
    # constants in capitals that the script neither defines nor the firmware has
    assigned = set()
    for names in re.findall(r'(?<![.:\w])([A-Za-z_][A-Za-z0-9_]*(?:\s*,\s*[A-Za-z_][A-Za-z0-9_]*)*)\s*=[^=]', code):
        assigned.update(n.strip() for n in names.split(","))
    assigned |= set(re.findall(r'local\s+([A-Za-z_][A-Za-z0-9_, ]*)', code) and
                    [n.strip() for l in re.findall(r'local\s+([A-Za-z_][A-Za-z0-9_, ]*)', code)
                     for n in l.split(",")])
    for name in CAPS.findall(code):
        if name not in lazy and name not in assigned and name not in LUA_GLOBALS:
            count(name + " (constant)")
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
    modules, objects, lazy, stubs = registered(a.firmware)
    for path in a.scripts:
        missing = check(path, modules, objects, lazy, stubs)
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
