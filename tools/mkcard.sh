#!/usr/bin/env bash
# mkcard.sh - a card directory for build/electra with the firmware's compat
# presets in slots (PLAN.md 3.6):
#   bank 1 slot 1 (p000): compat, slot 2 (p001): stress-max,
#   slot 3 (p002): stress-mixed, slot 4 (p003): stress-sysex
# each with its Lua script. The firmware creates the rest of the layout on
# its first boot.
#
#   tools/mkcard.sh DIR [FIRST]  (DIR is emptied first; FIRST, e.g.
#                                stress-mixed, goes to slot 1 and the
#                                others follow in their order; or FIRST is
#                                an .epr file, with its .lua beside it, put
#                                in slot 1 before the four)
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
PRESETS="$REPO/firmware-mk1/tools/compat/presets"
[ $# -ge 1 ] && [ $# -le 2 ] || { echo "usage: $0 DIR [FIRST]" >&2; exit 2; }
DIR=$1
ORDER="compat stress-max stress-mixed stress-sysex"
EXTRA=""
if [ $# -eq 2 ]; then
	case "$2" in
	*.epr)	# a preset file (relative to the repository), its .lua beside it
		EXTRA=$2
		[ -f "$EXTRA" ] || EXTRA="$REPO/$2"
		[ -f "$EXTRA" ] || { echo "$0: no preset $2" >&2; exit 2; } ;;
	*)	[ -f "$PRESETS/$2.epr" ] || { echo "$0: no preset $2" >&2; exit 2; }
		ORDER="$2 $(echo $ORDER | tr ' ' '\n' | grep -vx "$2" | tr '\n' ' ')" ;;
	esac
fi
rm -rf "$DIR" "$DIR.eeprom"
mkdir -p "$DIR/ctrlv2"
slot=0
if [ -n "$EXTRA" ]; then
	cp "$EXTRA" "$DIR/ctrlv2/p000.epr"
	[ -f "${EXTRA%.epr}.lua" ] && cp "${EXTRA%.epr}.lua" "$DIR/ctrlv2/p000.lua"
	slot=1
fi
for name in $ORDER; do
	n=$(printf '%03d' $slot)
	cp "$PRESETS/$name.epr" "$DIR/ctrlv2/p$n.epr"
	[ -f "$PRESETS/$name.lua" ] && cp "$PRESETS/$name.lua" "$DIR/ctrlv2/p$n.lua"
	slot=$((slot + 1))
done
echo "$DIR: $(ls "$DIR/ctrlv2" | tr '\n' ' ')"
