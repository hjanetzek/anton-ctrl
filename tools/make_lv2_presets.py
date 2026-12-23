#!/usr/bin/env python3
"""make_lv2_presets.py - anton.lv2's manifest and its LV2 banks and presets
(docs/lv2-plugin-plan.md P1), made from the shipped presets (presets/: a
bank per folder, Automation, Sequencer and MPE, a preset per .eproj or .epr).

    tools/make_lv2_presets.py BUNDLE [--presets presets] [--binary anton.so]
        [--widget plugins/lv2/widget/manifest.ttl]

writes BUNDLE/manifest.ttl (the plugin, its data files, each bank with its
label, each preset; with --widget the zynthian widget's statements merged in)
and BUNDLE/presets.ttl (a pset:Bank per folder, a pset:Preset per file: its
label the file's name with "_" as a space, its state only the key
<urn:anton:lv2#preset>, the file's path under the bundle's presets/, which
the plugin loads) and copies the preset files into BUNDLE/presets/. Standard
library only; the output is deterministic (sorted).

The banks are declared in manifest.ttl with their labels (and again in
presets.ttl): zynthian reads a bank's label from the world lilv loads at
start, the manifests, without loading presets.ttl, and showed the bank URIs
(as zynthian-fm1player's gen_ttl.py does).
"""
import argparse
import re
import shutil
import sys
from pathlib import Path

sys.dont_write_bytecode = True

REPO = Path(__file__).resolve().parent.parent
PLUGIN = "urn:anton:lv2"

PREFIXES = """@prefix lv2:   <http://lv2plug.in/ns/lv2core#> .
@prefix pset:  <http://lv2plug.in/ns/ext/presets#> .
@prefix rdfs:  <http://www.w3.org/2000/01/rdf-schema#> .
@prefix state: <http://lv2plug.in/ns/ext/state#> .
"""


def ident(text):
    return re.sub(r"[^a-z0-9]+", "_", text.lower()).strip("_")


def quoted(text):
    return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'


def banks(presets):
    """[(bank name, [(label, relative path)])], sorted"""
    out = []
    for folder in sorted(p for p in presets.iterdir() if p.is_dir()):
        files = sorted(f for f in folder.iterdir() if f.suffix in (".eproj", ".epr"))
        if files:
            out.append((folder.name, [(f.stem.replace("_", " "), "%s/%s" % (folder.name, f.name))
                                      for f in files]))
    return out


def merge_widget(manifest, widget):
    """the widget's statements after the manifest's, its @prefix lines with the manifest's
    (those not there yet), its comments left out"""
    prefixes, body = [], []
    for line in widget.splitlines():
        if line.startswith("@prefix"):
            if line.split()[1] not in manifest[0]:
                prefixes.append(line)
        elif not line.startswith("#"):
            body.append(line)
    head = manifest[0] + "".join(l + "\n" for l in prefixes)
    return [head] + manifest[1:] + ["\n# the zynthian widget (plugins/lv2/widget/manifest.ttl)\n"
                                    + "\n".join(body).strip("\n") + "\n"]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("bundle")
    parser.add_argument("--presets", default=str(REPO / "presets"))
    parser.add_argument("--binary", default="anton.so")
    parser.add_argument("--widget", help="the zynthian widget's manifest.ttl, merged in")
    args = parser.parse_args()
    bundle = Path(args.bundle)
    presets = Path(args.presets)
    bundle.mkdir(parents=True, exist_ok=True)
    found = banks(presets)

    manifest = [PREFIXES, "<%s>\n    a lv2:Plugin ;\n    lv2:binary <%s> ;\n"
                "    rdfs:seeAlso <anton.ttl> , <presets.ttl> .\n" % (PLUGIN, args.binary)]
    body = [PREFIXES]
    for bank, items in found:
        bank_uri = "urn:anton:bank:%s" % ident(bank)
        manifest.append("\n<%s>\n    a pset:Bank ;\n    lv2:appliesTo <%s> ;\n    rdfs:label %s ;\n"
                        "    rdfs:seeAlso <presets.ttl> .\n" % (bank_uri, PLUGIN, quoted(bank)))
        body.append("\n<%s>\n    a pset:Bank ;\n    lv2:appliesTo <%s> ;\n    rdfs:label %s .\n"
                    % (bank_uri, PLUGIN, quoted(bank)))
        for label, rel in items:
            uri = "urn:anton:preset:%s:%s" % (ident(bank), ident(label))
            manifest.append("\n<%s>\n    a pset:Preset ;\n    lv2:appliesTo <%s> ;\n"
                            "    rdfs:seeAlso <presets.ttl> .\n" % (uri, PLUGIN))
            body.append("\n<%s>\n    a pset:Preset ;\n    lv2:appliesTo <%s> ;\n"
                        "    pset:bank <%s> ;\n    rdfs:label %s ;\n    state:state [\n"
                        "        <%s#preset> %s\n    ] .\n"
                        % (uri, PLUGIN, bank_uri, quoted(label), PLUGIN, quoted(rel)))
            target = bundle / "presets" / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(presets / rel, target)
    if args.widget:
        manifest = merge_widget(manifest, Path(args.widget).read_text())
    (bundle / "manifest.ttl").write_text("".join(manifest))
    (bundle / "presets.ttl").write_text("".join(body))
    print("%s: %d banks, %d presets" % (bundle, len(found), sum(len(i) for _, i in found)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
