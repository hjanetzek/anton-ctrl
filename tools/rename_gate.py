#!/usr/bin/env python3
"""rename_gate.py - the grep gate of the rename to Anton (docs/rename-plan.md §6).

Lists every remaining "electra" (any case) and old C prefix ze_/ZE_ in this repository's tracked files,
outside firmware-mk1/ and cli/ (Electra One's code), with its class. Each hit
must be covered by a pattern of the allow-list below; a hit no pattern covers
is UNKNOWN and fails the gate. A second check: ELECTRA_HOST is gone from
firmware-mk1/ (our host build switch is ANTON_HOST there).

    tools/rename_gate.py            the unknown hits and a count per class
    tools/rename_gate.py --all      every hit with its class
    tools/rename_gate.py --class C  the hits of one class

Exit 0: clean; 1: unknown hits or ELECTRA_HOST left.
"""

import argparse
import re
import subprocess
import sys
from collections import Counter
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

# (class, pattern): a hit is allowed where a pattern's match on the line spans it.
ALLOW = [
    # what the real unit is and does: nominative use, kept
    ("compat", r"Electra One(?:'s)?"),
    ("compat", r"Electra SysEx|Electra info"),
    # protocol and format ids, byte for byte
    ("format", r"electra-state"),
    ("format", r'"ZE"'),
    # the ALSA client and port names of the unit's USB device: the editor,
    # electraone-cli and the firmware's compat harness find the ports by them
    ("device-names", r"Electra (?:Controller|Port [12]|CTRL)(?: Electra (?:Port [12]|CTRL))?"),
    # upstream identifiers of the firmware (its code, its log texts)
    ("upstream", r"\b(?:ElectraMidi|processElectraSysex|handleElectraSysex|ElectraCommand(?:\.h)?"
                 r"|executeElectraLua|electraLuaEnter|electraLuaLeave|sendElectraInfo"
                 r"|electra\.dataFile"
                 r"|ELECTRA_TRACE(?:_BUFFER_SIZE)?|ELECTRA_BENCHMARK|ELECTRA_INFO"
                 r"|START_ELECTRA_APPLICATION|pins_electra\.h"
                 r"|electra_(?:midi|trace|compat|preset|jlink)(?:\.py)?|electra-firmware-tools)"),
    ("upstream", r"_?electraInfo_\w*|Not[_ ]an[_ ]Electra\.One[_ ]message|the Electra system exclusive protocol"),
    # upstream's third app and the firmware's own splash text
    ("upstream", r"Electra Link|\"electra one"),
    # third parties' names for the real product
    ("third-party", r"(?:lib)?electraone[\w./-]*|ELECTRAONE_\w+|github\.com/electraone[\w./-]*"),
    ("third-party", r"(?:https?://)?(?:[\w-]+\.)*electra\.one[\w./#-]*"),
    ("third-party", r"zynthian_ctrldev_electra_one(?:\.py)?"),
    ("third-party", r"DrivenByMoss(?:'s)? Electra(?: One)? (?:controller|support|extension)"),
    ("third-party", r"Electra(?: One)? (?:controller|extension) (?:of|in|for) DrivenByMoss"),
    # zynthian-ui's names before its rename (done 2026-12-06: zynthian_engine_anton,
    # GridModel, zyngine/anton_layout.py), quoted in dated plans and origin
    # notes, and the electra-engine session's name: history, not ours to rename
    ("zynthian", r"zyngine/electra_layout(?:\.py)?|electra_layout_fixture(?:\.py|\.json)?"
                 r"|zynthian_engine_electra(?:\.py)?|zynthian_electra_model(?:\.py)?|ElectraModel"
                 r"|electra-engine(?:'s)?(?:\.md)?|\belectra-(?:ui|layout)\b|qt-electra-layout(?:\.md)?|ZYNTHIAN_ELECTRA_\w+"
                 r"|electra-(?:NN|\d\d)\b|(?:presets|<data>|zynthian-my-data|zynthian)/electra\b[\w/<>.-]*"),
    # the repository's directory until R5 moves it (recorded paths, the hub)
    ("repo-dir", r"(?:~|/home/\w+)/bastel/github/electra-one\b[\w/.-]*"),
    # history: refs that exist under their old names, branch names in dated notes
    ("history", r"electra-host-before-[\w-]+"),
    # the old per-worktree firmware branches (new ones are anton-host-NAME)
    ("history", r"electra-host-[a-z0-9]+\b"),
    ("history", r"\(was (?:ze_/ZE_|libzynelectra\.so|zynelectra\.h)\)"),
]

# a line with a date or a commit range: a dated note, whose old names are history
DATED = re.compile(r"\b20\d\d-\d\d-\d\d\b|\b[0-9a-f]{7,}\.\.")
HISTORY_IN_DATED = re.compile(r"electra-host(?:-[\w-]+)?|libzynelectra[\w.]*|zynelectra[\w./-]*"
                              r"|\bze_\w*|\bZE_\w*|ELECTRA_TOOLS|build(?:-\w+)?/electra\b")

# whole files: the rename plan itself names the old names (its mapping)
FILES = {"docs/rename-plan.md": "plan", "tools/rename_gate.py": "plan"}

HIT = re.compile(r"(?i:electra)|\bze_|\bZE_")
COMMENT = re.compile(r"^\s*(?:#+|//+|\*+|--+|/\*+|\"|>)?\s*")


def allowed_spans(line, next_line):
    spans = []
    for cls, pattern in ALLOW:
        for m in re.finditer(pattern, line):
            spans.append((m.start(), m.end(), cls))
    # "Electra" at the end of a line, "One" or "SysEx" first on the next: reflowed prose
    m = re.search(r"Electra\s*$", line)
    if m and re.match(r"(?:One|SysEx)\b", COMMENT.sub("", next_line, count=1)):
        spans.append((m.start(), m.end(), "compat"))
    if DATED.search(line):
        for m in HISTORY_IN_DATED.finditer(line):
            spans.append((m.start(), m.end(), "history"))
    return spans


def classify(path, lines):
    for number, line in enumerate(lines, 1):
        if not HIT.search(line):
            continue
        next_line = lines[number] if number < len(lines) else ""
        spans = None
        for m in HIT.finditer(line):
            if path in FILES:
                yield number, FILES[path], line
                continue
            if spans is None:
                spans = allowed_spans(line, next_line)
            covering = [cls for start, end, cls in spans if start <= m.start() and m.end() <= end]
            yield number, covering[0] if covering else "UNKNOWN", line


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--all", action="store_true", help="every hit with its class")
    parser.add_argument("--class", dest="only", help="the hits of one class")
    args = parser.parse_args()

    files = subprocess.run(["git", "-C", str(REPO), "grep", "-l", "-I", "-E", "-e", "[Ee][Ll][Ee][Cc][Tt][Rr][Aa]",
                            "-e", "\\b(ze|ZE)_", "--",
                            ":!firmware-mk1", ":!cli"],
                           capture_output=True, text=True).stdout.split()
    counts = Counter()
    unknown = 0
    for path in files:
        text = (REPO / path).read_text(errors="replace")
        for number, cls, line in classify(path, text.split("\n")):
            counts[cls] += 1
            if cls == "UNKNOWN":
                unknown += 1
            if args.all or cls == "UNKNOWN" or cls == args.only:
                print("%-12s %s:%d: %s" % (cls, path, number, line.strip()[:160]))

    left = subprocess.run(["git", "-C", str(REPO / "firmware-mk1"), "grep", "-n", "ELECTRA_HOST"],
                          capture_output=True, text=True).stdout.strip()
    if left:
        print(left)
    print("hits per class: " + ", ".join("%s %d" % kv for kv in sorted(counts.items())))
    print("firmware-mk1: ELECTRA_HOST %s" % ("LEFT (%d lines)" % len(left.split("\n")) if left else "gone"))
    if unknown or left:
        print("FAIL rename gate: %d unknown hits" % unknown)
        return 1
    print("PASS rename gate")
    return 0


if __name__ == "__main__":
    sys.exit(main())
