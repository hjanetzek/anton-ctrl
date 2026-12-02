#!/usr/bin/env python3
"""lv2_to_electra.py - an LV2 plugin's zynthian controller pages as an Electra
One mk2 preset (docs/lv2-to-electra.md).

    tools/lv2/lv2_to_electra.py PLUGIN [--out DIR] [--name NAME] [--uri URI]
                                [--midi zynthian|cc] [--channel N]
                                [--colors HEX,HEX,...] [--color-by group|section|kind]
                                [--packing blocks|rows]
    tools/lv2/lv2_to_electra.py --list [--source DIR] [--json]

PLUGIN is an LV2 bundle (a directory of .ttl files), one .ttl file, or a
plugin URI, name or bundle name looked up in --source (default
~/bastel/github/zynthian-data/lv2-custom, the curated metadata zynthian
ships). A bundle with several plugins (calf.lv2) gives a preset each, unless
--uri picks one; a plugin without controls none.

For each preset: OUT/<name>.eproj (an editor project with an mk2 layout, for
app.electra.one), OUT/<name>.epr and OUT/<name>.lua (the preset and its
script as the firmware reads them, through tools/eproj_convert.py) and
OUT/<name>.map.json (what each control addresses). More than 12 pages of
controls give several presets, "<name> 1", "<name> 2", ...

The pieces: ttl.py reads the Turtle, lv2model.py describes the ports and
zynthian's pages as zynthian-ui does, electra_layout.py (no TTL) lays the
pages out and writes the project. Addressing (--midi zynthian, default): the
NRPN number is the port index, 8192 + n for patch:writable parameters (n:
their position sorted by symbol), on --channel; --midi cc: CCs channel by
channel from --channel, for zynthian's MIDI learn (the .map.json carries a
snapshot "midi_learn" fragment). --packing blocks (default): a zynthian
page a 2 x 2 block of the grid; rows: the controls in rows of 6, a section
from a new row (docs/zynthian-page-model.md §10). Standard library only.
"""
import argparse
import json
import math
import re
import sys
from pathlib import Path

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))
import electra_layout as layout  # noqa: E402
import eproj_convert  # noqa: E402
import lv2model  # noqa: E402

DEFAULT_SOURCE = Path.home() / "bastel/github/zynthian-data/lv2-custom"
PARAM_BASE = 8192   # NRPN numbers of patch:writable parameters


def addresses(plugin):
    """symbol -> NRPN number: the port index; 8192 + the position among the
    patch:writable parameters sorted by symbol (they have no index)."""
    numbers = {p.symbol: p.index for p in plugin.ports}
    for n, symbol in enumerate(sorted(p.symbol for p in plugin.params)):
        numbers[symbol] = PARAM_BASE + n
    return numbers


def to_control(port, address):
    return layout.Control(
        port.name, port.symbol, port.kind, port.minimum, port.maximum, port.default,
        port.points, port.logarithmic, port.unit, port.envelope, port.group_name,
        address=address, cc_hint=port.cc_hint, index=port.index)


def screens(plugin):
    """zynthian's controller pages of the plugin, as electra_layout wants them."""
    numbers = addresses(plugin)
    return [(name, key, group, [to_control(p, numbers[p.symbol]) for p in ports])
            for name, key, group, ports in plugin.zynthian_pages()]


def find_plugins(spec, source, uri=None):
    path = Path(spec).expanduser()
    if path.exists():
        plugins = lv2model.load_bundle(path)
    else:
        plugins = []
        for bundle in sorted(Path(source).glob("*.lv2")):
            for plugin in lv2model.load_bundle(bundle):
                if spec in (plugin.uri, plugin.name) or spec.lower() == plugin.name.lower() \
                        or spec.lower() == bundle.name.lower().replace(".lv2", ""):
                    plugins.append(plugin)
        if not plugins:
            raise SystemExit("no plugin %r in %s (and no such file)" % (spec, source))
    if uri:
        plugins = [p for p in plugins if p.uri == uri]
        if not plugins:
            raise SystemExit("no plugin <%s> there" % uri)
    return plugins


def summary(plugin, packing="blocks"):
    """The counts of the results table (docs/lv2-to-electra.md)."""
    scr = screens(plugin)
    pages = layout.pages_of(scr, packing)
    cells = [c for page in pages for c in page.cells]
    shown = [c for _, _, _, cs in scr for c in cs]
    mapped = [p for c in cells for p in c.ports]
    return {
        "ports": len(plugin.ports), "params": len(plugin.params),
        "outputs": len(plugin.outputs),
        "hidden": sum(p.not_on_gui for p in plugin.controllers()),
        "controls": len(mapped), "zynthian_pages": len(scr),
        "pages": len(pages), "presets": math.ceil(len(pages) / layout.MAX_PAGES),
        "envelopes": sum(1 for c in cells if c.envelope),
        "lists": sum(1 for c in mapped if c.kind == "list"),
        "pads": sum(1 for c in mapped if c.kind in ("toggle", "trigger")),
        "log": sum(1 for c in mapped if layout.binding_kind(c) == layout.K_LOG),
        "log_linear": sum(1 for c in mapped if c.logarithmic and c.kind == "float"
                          and layout.binding_kind(c) != layout.K_LOG),
        "paths": sum(1 for c in shown if c.kind == "path"),
        "env_stages_unmapped": sum(1 for c in mapped if c.envelope in ("delay", "hold", "fade")),
    }


def safe_filename(name):
    return re.sub(r"[^A-Za-z0-9._ +-]", "_", name).strip() or "plugin"


def convert(plugin, args):
    scr = screens(plugin)
    if not layout.pages_of(scr, args.packing):
        print("%s: no controls to map, no preset" % plugin.name, file=sys.stderr)
        return []
    options = layout.Options(args.midi, args.channel, args.colors, args.color_by, args.packing)
    description = ("%s <%s>, from zynthian's LV2 metadata by tools/lv2/lv2_to_electra.py"
                   % (plugin.name, plugin.uri))
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    written = []
    for title, project, lua, mapping in layout.build_projects(
            args.name or plugin.name, plugin.uri, scr, options, description):
        stem = out / safe_filename(title)
        stem.with_suffix(".eproj").write_text(json.dumps(project, indent=1), encoding="utf-8")
        preset = eproj_convert.convert(project, "mk2")
        stem.with_suffix(".epr").write_text(json.dumps(preset, separators=(",", ":")),
                                            encoding="utf-8")
        stem.with_suffix(".lua").write_text(lua, encoding="utf-8")
        mapping["plugin"] = plugin.name
        if args.midi == "cc":
            mapping["midi_learn"] = midi_learn_fragment(mapping["controls"])
        stem.with_suffix(".map.json").write_text(json.dumps(mapping, indent=1), encoding="utf-8")
        written.append((stem, preset))
        print("%s: %d controls, %d pages -> %s.epr" % (title, len(preset["controls"]),
                                                       len(preset["pages"]), stem), file=sys.stderr)
    return written


def midi_learn_fragment(controls):
    """zynthian's snapshot "midi_learn" entries (zynthian_state_manager.
    get_midi_capture_state) for --midi cc: key "<chain id><channel><cc>" in hex
    (ff: global), value [[processor id, symbol]]; PROC_ID is the processor's id
    in the snapshot, to fill in."""
    entries = {}
    for m in controls:
        key = "ff%02x%02x" % (m["channel"] - 1, m["cc"])
        entries.setdefault(key, []).append(["PROC_ID", m["symbol"]])
    return entries


def list_plugins(source, as_json, packing="blocks"):
    rows = []
    for bundle in sorted(Path(source).glob("*.lv2"), key=lambda p: p.name.lower()):
        try:
            plugins = lv2model.load_bundle(bundle)
        except Exception as e:  # noqa: BLE001
            print("%s: %s" % (bundle.name, e), file=sys.stderr)
            continue
        if not plugins:
            rows.append({"bundle": bundle.name, "plugin": None})
        for plugin in plugins:
            rows.append(dict(bundle=bundle.name, plugin=plugin.name, uri=plugin.uri,
                             **summary(plugin, packing)))
    if as_json:
        print(json.dumps(rows, indent=1))
        return
    print("%-24s %-32s %5s %5s %5s %5s %5s %5s %4s" % (
        "bundle", "plugin", "ports", "param", "ctrls", "zpage", "pages", "pres", "env"))
    for r in rows:
        if r["plugin"] is None:
            print("%-24s %-32s" % (r["bundle"][:24], "(no plugin description)"))
            continue
        print("%-24s %-32s %5d %5d %5d %5d %5d %5d %4d" % (
            r["bundle"][:24], r["plugin"][:32], r["ports"], r["params"], r["controls"],
            r["zynthian_pages"], r["pages"], r["presets"], r["envelopes"]))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0],
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("plugin", nargs="?", help="bundle, .ttl, plugin URI or name")
    parser.add_argument("--out", default=".", help="output directory")
    parser.add_argument("--name", help="preset name (default: the plugin's)")
    parser.add_argument("--uri", help="the plugin of a bundle with several")
    parser.add_argument("--source", default=str(DEFAULT_SOURCE),
                        help="bundles to look a URI or name up in, and to --list")
    parser.add_argument("--list", action="store_true", help="the plugins in --source")
    parser.add_argument("--json", action="store_true", help="--list as JSON")
    parser.add_argument("--midi", choices=("zynthian", "cc"), default="zynthian")
    parser.add_argument("--channel", type=int, default=1,
                        help="MIDI channel (the first one with --midi cc)")
    parser.add_argument("--colors", help="palette, comma-separated hex (default %s)"
                        % ",".join(layout.PALETTE))
    parser.add_argument("--color-by", choices=("group", "section", "kind"), default="group")
    parser.add_argument("--packing", choices=layout.PACKINGS, default="blocks",
                        help="a zynthian page a 2x2 block (default), or rows of 6 controls")
    args = parser.parse_args()
    if args.list:
        list_plugins(args.source, args.json, args.packing)
        return 0
    if not args.plugin:
        parser.error("a plugin, or --list")
    if not 1 <= args.channel <= 16:
        parser.error("--channel 1-16")
    for plugin in find_plugins(args.plugin, args.source, args.uri):
        convert(plugin, args)
    return 0


if __name__ == "__main__":
    sys.exit(main())
