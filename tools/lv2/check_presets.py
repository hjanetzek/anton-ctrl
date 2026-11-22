#!/usr/bin/env python3
"""check_presets.py - load presets in build/electra, headless, one at a time,
and report what the firmware said about each (docs/lv2-to-electra.md).

    tools/lv2/check_presets.py PRESET.epr ... [--port 5601] [--json]
                               [--sim FILE.sim] [--logs DIR]

Each .epr is loaded with the .lua beside it (or an .eproj as it is) on a
fresh card. Reported per preset: loaded or not (the firmware's "preset
loaded" line), the controls and pages in the file, the preset parser's
complaints (log lines from Preset::parse... and the JSON reader) and Lua
errors (" lua ... error", "attempt to"). With --sim, an electra_sim.py script
runs against each preset after it loads (its result is reported too).
Exit status 1 when any preset fails. Standard library only.
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True
REPO = Path(__file__).resolve().parent.parent.parent
CTL = REPO / "tools" / "electra_ctl.py"
SIM = REPO / "tools" / "electra_sim.py"

LUA_ERROR = re.compile(r" lua .*error| lua .*attempt to|attempt to (call|index|perform|compare)")
# the firmware logs much at "error" level; a preset's problems are error
# lines of the parser (Preset::..., parse..., "failed", "broken", JSON)
PARSE_ERROR = re.compile(r"^\s*[0-9.]+\s+error\s+.*(Preset::|parse[A-Z]|failed|broken|JSON|"
                         r"not valid|no room|too many|unknown)")
NOISE = re.compile(r"Snapshots::|Database::|createSnapshot|Config::load|initiali[sz]ed|initialided")


def ctl(port, *command, timeout=0.3):
    return subprocess.run([sys.executable, str(CTL), "--port", str(port), "--timeout", str(timeout),
                           *command], capture_output=True, text=True)


def check(preset, port, electra, sim=None, logs=None):
    preset = Path(preset)
    work = Path(tempfile.mkdtemp(prefix="lv2check-"))
    card = work / "card"
    log = (Path(logs) / (preset.stem + ".log")) if logs else work / "electra.log"
    args = [str(electra), "--headless", "--no-alsa", "--port", str(port), "--card", str(card),
            "--load", str(preset)]
    result = {"preset": str(preset)}
    if preset.suffix == ".epr":
        data = json.loads(preset.read_text(encoding="utf-8"))
        result["controls"] = len(data.get("controls", []))
        result["pages"] = len(data.get("pages", []))
    with open(log, "w") as out:
        process = subprocess.Popen(args, stdout=out, stderr=subprocess.STDOUT)
    try:
        for _ in range(60):
            if ctl(port, "ping", timeout=0.2).returncode == 0:
                break
            if process.poll() is not None:
                break
            time.sleep(0.1)
        time.sleep(2.5)
        if sim and process.poll() is None:
            run = subprocess.run([sys.executable, str(SIM), "--port", str(port), str(sim)],
                                 capture_output=True, text=True)
            result["sim"] = "ok" if run.returncode == 0 else run.stdout.strip().splitlines()[-1:]
        if process.poll() is None:
            ctl(port, "quit")
        try:
            process.wait(10)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
    finally:
        text = Path(log).read_text(errors="replace")
        shutil.rmtree(work, ignore_errors=True)
    lines = text.splitlines()
    result["loaded"] = any("preset loaded" in line for line in lines)
    result["lua_errors"] = [l.strip() for l in lines if LUA_ERROR.search(l)]
    result["parse_errors"] = [l.strip() for l in lines
                              if PARSE_ERROR.search(l) and not NOISE.search(l) and "lua" not in l]
    if process.returncode not in (0, None):
        result["exit"] = process.returncode
    result["ok"] = (result["loaded"] and not result["lua_errors"] and not result["parse_errors"]
                    and result.get("sim", "ok") == "ok" and "exit" not in result)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("presets", nargs="+")
    parser.add_argument("--port", type=int, default=5601)
    parser.add_argument("--electra", default=str(REPO / "build" / "electra"))
    parser.add_argument("--sim")
    parser.add_argument("--logs")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    if args.logs:
        Path(args.logs).mkdir(parents=True, exist_ok=True)
    results = []
    failed = 0
    for preset in args.presets:
        r = check(preset, args.port, args.electra, args.sim, args.logs)
        results.append(r)
        failed += not r["ok"]
        if not args.json:
            print("%s %s: %s controls, %s pages, %d parse errors, %d Lua errors%s" % (
                "PASS" if r["ok"] else "FAIL", Path(preset).name, r.get("controls", "?"),
                r.get("pages", "?"), len(r["parse_errors"]), len(r["lua_errors"]),
                "" if r.get("sim", "ok") == "ok" else ", sim: %s" % r["sim"]))
            for line in (r["parse_errors"] + r["lua_errors"])[:5]:
                print("    " + line)
    if args.json:
        print(json.dumps(results, indent=1))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
