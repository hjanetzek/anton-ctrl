#!/usr/bin/env python3
"""lv2_test.py - tools/lv2 (docs/lv2-to-electra.md) on its own fixture,
tests/fixtures/lv2/mapping-test.lv2 (a made-up plugin with one port for each
mapping case).

    tests/lv2_test.py [--no-emulator] [--port 5610]

Checks the Turtle reader on tricky syntax, zynthian's pages as lv2model.py
derives them, the converted preset (.epr: control types, values, NRPN
numbers, knobs, envelopes, labels, pages), the Lua (formatter table, the
SysEx binding) and the --midi cc variant; then loads the preset in
build/electra (tools/lv2/check_presets.py): no parse or Lua errors, the
announcement answered on the driver's hello, a knob sending its NRPN and an
incoming NRPN moving the control. Exit status 0 when everything holds.
"""
import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools" / "lv2"))
import lv2model  # noqa: E402
import ttl  # noqa: E402

FIXTURE = REPO / "tests" / "fixtures" / "lv2" / "mapping-test.lv2"
CONVERT = REPO / "tools" / "lv2" / "lv2_to_electra.py"
CHECK = REPO / "tools" / "lv2" / "check_presets.py"

failures = []


def check(condition, what):
    if not condition:
        failures.append(what)
        print("FAIL " + what)


def test_ttl():
    g = ttl.Graph()
    g.parse('''@prefix : <http://ex/#> . PREFIX x: <http://x/>
    @base <http://base/dir/> .
    :a :p "one" , 'two'@en , """three
    lines""" , "4"^^<http://www.w3.org/2001/XMLSchema#integer> ; :q 1.5e1 , -2 , .5 , true ;
       :r [ :s ( 1 2 ) ] ; :t <rel> ; :u _:b . _:b :v x:w .  # comment
    ''')
    vals = [str(v) for v in g.objects("http://ex/#a", "http://ex/#p")]
    check(vals == ["one", "two", "three\n    lines", "4"], "ttl: literals %r" % vals)
    q = [ttl.number(v) for v in g.objects("http://ex/#a", "http://ex/#q")]
    check(q[:3] == [15.0, -2, 0.5], "ttl: numbers %r" % q)
    check(g.value("http://ex/#a", "http://ex/#t") == "http://base/dir/rel", "ttl: relative IRI")
    r = g.value("http://ex/#a", "http://ex/#r")
    lst = g.value(r, "http://ex/#s")
    check(ttl.number(g.value(lst, ttl.RDF + "first")) == 1, "ttl: collection")
    b = g.value("http://ex/#a", "http://ex/#u")
    check(g.value(b, "http://ex/#v") == "http://x/w", "ttl: labelled blank node")
    check(lv2model.lilv_symbol("https://github.com/tiagolr/ripplerx:mallet_type")
          == "ripplerx_mallet_type", "lilv symbol of a parameter URI")


def test_model():
    plugin, = lv2model.load_bundle(FIXTURE)
    check(plugin.name == "Mapping Test", "plugin name")
    check(len(plugin.ports) == 48 and len(plugin.params) == 2 and len(plugin.outputs) == 1,
          "ports/params/outputs %d/%d/%d" % (len(plugin.ports), len(plugin.params),
                                             len(plugin.outputs)))
    pages = [(n, [p.symbol for p in ps]) for n, _, _, ps in plugin.zynthian_pages()]
    names = [n for n, _ in pages]
    check(names == ["Master", "Amp Env", "Osc - Main", "Osc - Mod", "Filter 1", "Filter 2",
                    "Filter Env", "Mod Env", "Params 1", "Params 2", "Steps 1", "Steps 2",
                    "Steps 3", "Steps 4", "Steps 5"], "zynthian pages %r" % names)
    params = dict(pages)["Params 1"]
    check("hidden" not in params and "orphan" in params, "notOnGUI left out, no-symbol group in Params")
    kinds = {p.symbol: p.kind for p in plugin.controllers()}
    check(kinds["level"] == "list" and kinds["osc_sync"] == "toggle" and kinds["reset"] == "trigger"
          and kinds["enabled"] == "toggle" and kinds["sample"] == "path", "kinds %r" % kinds)
    cutoff = [p for p in plugin.ports if p.symbol == "cutoff"][0]
    check(cutoff.logarithmic and cutoff.unit == "Hz" and cutoff.cc_hint == 74, "cutoff port")
    ftype = [p for p in plugin.ports if p.symbol == "flt_type"][0]
    check([v for v, _ in ftype.points] == [0, 1, 2], "scale points sorted by value")


def convert(out, *extra):
    run = subprocess.run([sys.executable, str(CONVERT), str(FIXTURE), "--out", str(out), *extra],
                         capture_output=True, text=True)
    check(run.returncode == 0, "conversion: %s" % run.stderr.strip())
    return json.loads((out / "Mapping Test.epr").read_text())


def test_preset(out):
    preset = convert(out)
    check([p["name"] for p in preset["pages"]] == ["Master/Amp/Osc +", "Steps"],
          "pages %r" % preset["pages"])
    by_name = {c["name"]: c for c in preset["controls"]}
    check(len(preset["controls"]) == 43, "43 controls, got %d" % len(preset["controls"]))

    def nrpn(c, i=0):
        m = c["values"][i]["message"]
        return m["type"], m["parameterNumber"], m.get("min"), m.get("max")

    env = by_name["Amp Env"]
    check(env["type"] == "adsr" and env["bounds"] == [354, 28, 313, 146], "adsr over a block")
    stages = {i["valueId"]: i["potId"] for i in env["inputs"]}
    check(stages == {"attack": 3, "decay": 9, "sustain": 4, "release": 10},
          "adsr knobs in zynthian's order %r" % stages)
    check([v["message"]["parameterNumber"] for v in env["values"]] == [2, 3, 4, 5], "adsr NRPNs")
    adr = by_name["Filter Env"]
    check(adr["type"] == "adr" and len(adr["values"]) == 3, "adr from names")
    check(all(by_name[n]["type"] == "fader" for n in ("Mod Delay", "Mod Attack", "Mod Hold")),
          "delay/hold envelope as faders")
    wave = by_name["Waveform"]
    check(wave["type"] == "list" and nrpn(wave) == ("nrpn", 6, 0, 3)
          and wave["values"][0]["defaultValue"] == 1, "enumeration list %r" % (nrpn(wave),))
    overlays = {o["id"]: o["items"] for o in preset["overlays"]}
    check([i["label"] for i in overlays[wave["values"][0]["overlayId"]]]
          == ["Sine", "Saw", "Square", 'Noise "white"'], "list labels")
    check(by_name["Level"]["type"] == "list", "scale points on a float: a list (zynthian's rule)")
    sync = by_name["Sync"]
    check(sync["type"] == "pad" and sync["mode"] == "toggle"
          and sync["values"][0]["message"]["onValue"] == 1
          and sync["values"][0]["defaultValue"] == "on", "toggle pad")
    check(by_name["Reset"]["mode"] == "momentary", "trigger pad")
    octave = by_name["Octave"]
    check(octave["values"][0]["min"] == -2 and octave["values"][0]["max"] == 2
          and nrpn(octave) == ("nrpn", 8, 0, 4) and octave["mode"] == "bipolar", "integer fader")
    tune = by_name["Fine Tune"]
    check(tune["mode"] == "bipolar" and tune["values"][0]["formatter"] == "lv2Format"
          and nrpn(tune) == ("nrpn", 7, 0, 16383), "bipolar float")
    cutoff = by_name["Cutoff"]
    check(nrpn(cutoff) == ("nrpn", 12, 0, 16383) and cutoff["values"][0]["defaultValue"] == 9278,
          "log fader default (1 kHz of 20-20000 Hz) %r" % cutoff["values"][0]["defaultValue"])
    check(by_name["Key Tracking"]["values"][0].get("formatter") == "lv2Format", "integer with unit")
    check(nrpn(by_name["Spread"]) == ("nrpn", 8193, 0, 16383), "patch:writable parameter at 8192+n")
    check("Hidden" not in by_name and "Sample" not in by_name and "Meter" not in by_name,
          "hidden, path and output left out")
    check(by_name["Step 1"]["pageId"] == 2, "a section that does not fit starts a page")
    check(by_name["Volume"]["bounds"][:2] == [20, 28] and by_name["Volume"]["inputs"][0]["potId"] == 1,
          "displayPriority: Master first")
    groups = [(g["pageId"], g["name"], g["bounds"][2]) for g in preset["groups"]]
    check((1, "Filter", 659) in groups and (1, "Osc Main", 325) in groups and (2, "Steps", 993) in groups,
          "group labels %r" % groups)
    lua = (out / "Mapping Test.lua").read_text()
    check('[12]={k="log",lo=20,hi=20000,d=0,u="Hz"}' in lua, "formatter entry of a log port")
    check('{12,1,"cutoff"}' in lua and '{8193,0,"spread"}' in lua, "SysEx binding table")
    mapping = json.loads((out / "Mapping Test.map.json").read_text())
    check(len(mapping["controls"]) == 48 and mapping["uri"] == "urn:electra-one:test:mapping",
          "map.json")

    preset_cc = convert(out / "cc", "--midi", "cc", "--channel", "3")
    cut = [c for c in preset_cc["controls"] if c["name"] == "Cutoff"][0]
    check(cut["values"][0]["message"]["type"] == "cc7"
          and cut["values"][0]["message"]["parameterNumber"] == 74, "cc: midi:binding hint")
    check(preset_cc["devices"][0]["channel"] == 3, "cc: first channel")
    learn = json.loads((out / "cc" / "Mapping Test.map.json").read_text())["midi_learn"]
    check(learn.get("ff024a") == [["PROC_ID", "cutoff"]], "cc: midi_learn fragment")
    return out / "Mapping Test.epr"


SIM = """\
wait 300
send port1 F0 7D 5A 45 10 F7
expect port1 F0 7D 5A 45 01 ~ urn:electra-one:test:mapping
expect port1 F0 7D 5A 45 02 00 1E 00 ~ volume
expect port1 F0 7D 5A 45 03 F7
pot 1 3
wait 300
expect port1 B0 62 1E
send port1 B0 63 00 B0 62 06 B0 06 00 B0 26 03
wait 300
send ctrl F0 00 21 45 08 0D 'local c = nil for _, id in ipairs({1,2,3,4,5,6,7,8}) do local x = controls.get(id) if x and x:getName() == "Waveform" then c = x end end print("wave=" .. c:getValue("value"):getMessage():getValue())' F7
expect ctrl F0 00 21 45 7F 00 ~ wave=3
"""


def test_emulator(epr, port):
    sim = epr.parent / "lv2.sim"
    sim.write_text(SIM)
    run = subprocess.run([sys.executable, str(CHECK), str(epr), "--port", str(port), "--sim", str(sim)],
                         capture_output=True, text=True)
    print(run.stdout.strip())
    check(run.returncode == 0, "emulator: %s" % run.stdout.strip())


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--no-emulator", action="store_true")
    parser.add_argument("--port", type=int, default=5610)
    args = parser.parse_args()
    test_ttl()
    test_model()
    with tempfile.TemporaryDirectory(prefix="lv2test-") as tmp:
        epr = test_preset(Path(tmp))
        electra = REPO / "build" / "electra"
        if not args.no_emulator and electra.exists():
            test_emulator(epr, args.port)
        elif not args.no_emulator:
            print("SKIP emulator: no build/electra")
    print("%s lv2_test: %d failures" % ("FAIL" if failures else "PASS", len(failures)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
