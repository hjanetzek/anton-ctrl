#!/usr/bin/env bash
# mkcard.sh - a card directory for build/electra with the firmware's compat
# presets in slots (PLAN.md 3.6):
#   bank 1 slot 1 (p000): compat, slot 2 (p001): stress-max,
#   slot 3 (p002): stress-mixed, slot 4 (p003): stress-sysex
# each with its Lua script. The firmware creates the rest of the layout on
# its first boot.
#
#   tools/mkcard.sh DIR        (DIR is emptied first)
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
PRESETS="$REPO/firmware-mk1/tools/compat/presets"
[ $# -eq 1 ] || { echo "usage: $0 DIR" >&2; exit 2; }
DIR=$1
rm -rf "$DIR" "$DIR.eeprom"
mkdir -p "$DIR/ctrlv2"
slot=0
for name in compat stress-max stress-mixed stress-sysex; do
	n=$(printf '%03d' $slot)
	cp "$PRESETS/$name.epr" "$DIR/ctrlv2/p$n.epr"
	[ -f "$PRESETS/$name.lua" ] && cp "$PRESETS/$name.lua" "$DIR/ctrlv2/p$n.lua"
	slot=$((slot + 1))
done
echo "$DIR: $(ls "$DIR/ctrlv2" | tr '\n' ' ')"
