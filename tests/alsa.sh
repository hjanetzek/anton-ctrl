#!/usr/bin/env bash
# alsa.sh - the MIDI ports over the real ALSA sequencer (PLAN.md 6, phase 5):
# build/electra with its sequencer client, driven by electraone-cli
# (build/cli/electraone, from the cli/ submodule), aseqdump and
# build/seqsysex (tests/tools/seqsysex.c). Skipped (exit 77) without a
# sequencer or without the tools.
#
#   tests/alsa.sh             builds build/seqsysex if needed
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
ELECTRA=${ELECTRA:-$REPO/build/electra}
CLI=${CLI:-$REPO/build/cli/electraone}
PORT=${PORT:-5101}
WORK="$HERE/build/alsa"
PRESETS="$REPO/firmware-mk1/tools/compat/presets"

skip() { echo "SKIP alsa: $*"; exit 77; }
[ -c /dev/snd/seq ] && [ -r /dev/snd/seq ] || skip "no ALSA sequencer (/dev/snd/seq)"
command -v aconnect > /dev/null && command -v aseqdump > /dev/null || skip "no aconnect/aseqdump (alsa-utils)"
[ -x "$CLI" ] || skip "no electraone-cli at $CLI (cmake -S cli -B build/cli && cmake --build build/cli)"
if [ ! -x "$REPO/build/seqsysex" ] || [ "$HERE/tools/seqsysex.c" -nt "$REPO/build/seqsysex" ]; then
	cc -O2 -o "$REPO/build/seqsysex" "$HERE/tools/seqsysex.c" -lasound || skip "cannot build seqsysex"
fi

rm -rf "$WORK"; mkdir -p "$WORK"
"$REPO/tools/mkcard.sh" "$WORK/card" > /dev/null
"$ELECTRA" --headless --port "$PORT" --card "$WORK/card" > "$WORK/electra.log" 2>&1 &
pid=$!
trap 'kill $pid 2> /dev/null; kill $dump 2> /dev/null' EXIT
for _ in $(seq 50); do
	"$REPO/tools/electra_ctl.py" --port "$PORT" --timeout 0.2 ping > /dev/null 2>&1 && break
	sleep 0.1
done
# the client of this instance (another may be running: its ports would
# match "CTRL" too)
client=$(aconnect -l | sed -n "s/^client \([0-9]*\): 'Electra Controller' .*pid=$pid\].*/\1/p")
[ -n "$client" ] || { echo "FAIL alsa: no sequencer client"; exit 1; }
cli() { "$CLI" --port "$client:2" "$@"; }
failed=0
check() {	# NAME COMMAND...: PASS if the command succeeds
	local name=$1; shift
	if "$@" > "$WORK/$name.out" 2>&1; then
		echo "ok   $name"
	else
		echo "FAIL $name ($(head -c 300 "$WORK/$name.out" | tr '\n' ' '))"
		failed=1
	fi
}
waitlog() {	# REGEX: within 10 s
	for _ in $(seq 100); do
		grep -qE "$1" "$WORK/electra.log" && return 0
		sleep 0.1
	done
	return 1
}

check ports bash -c "aconnect -l | grep -A5 \"^client $client:\" | grep -q 'Electra CTRL'"
check info bash -c "$(declare -f cli); CLI='$CLI' client=$client; cli info | grep -q '\"versionText\":\"v5.0.6\"'"

# a knob turn: the compat preset's CC 7 on Port 1, seen by aseqdump
aseqdump -p "$client:0" > "$WORK/aseqdump.out" 2>&1 &
dump=$!
sleep 0.5
"$REPO/tools/electra_ctl.py" --port "$PORT" pot 1 10 > /dev/null
sleep 0.5
kill $dump 2> /dev/null
check knob grep -qE 'Control change +0, controller 7, value 23' "$WORK/aseqdump.out"

# a preset and its script into bank 1 slot 7 with the cli (one SysEx
# message each, which RtMidi's ALSA backend sends as one event: at most
# 16 KB), then switch to it
check upload-small bash -c "$(declare -f cli); CLI='$CLI' client=$client
	cli preset set-slot -b 0 -s 6 && cli preset upload '$PRESETS/compat.epr' &&
	cli lua upload '$PRESETS/compat.lua' && cli preset switch -b 0 -s 6"
check loaded-small waitlog "Default preset loaded: filename=/ctrlv2/p006.epr"
check lua-small waitlog "Lua extension file initialized: file=ctrlv2/p006.lua"
check same-small cmp "$WORK/card/ctrlv2/p006.epr" "$PRESETS/compat.epr"
"$REPO/tools/electra_ctl.py" --port "$PORT" screenshot "$WORK/slot7.png" > /dev/null

# a large preset (stress-mixed, 150 KB) through the cli's staged File
# Transfer upload (256-byte chunks), with its script, into slot 9
check upload-large bash -c "$(declare -f cli); CLI='$CLI' client=$client
	cli files upload --location slots --type preset --bank 0 --slot 8 --no-progress '$PRESETS/stress-mixed.epr' &&
	cli files upload --location slots --type lua --bank 0 --slot 8 --id 2 --no-progress '$PRESETS/stress-mixed.lua' &&
	cli preset switch -b 0 -s 8"
check loaded-large waitlog "preset loaded: name='STRESS MIXED'"
check same-large cmp "$WORK/card/ctrlv2/p008.epr" "$PRESETS/stress-mixed.epr"
"$REPO/tools/electra_ctl.py" --port "$PORT" screenshot "$WORK/slot9.png" > /dev/null

# the same preset as one legacy upload message (01 01, 150 KB) in 256-byte
# sequencer events, as a kernel MIDI client delivers it: it reaches the
# CTRL upload path as ordered USB packets
python3 -c "
d = open('$PRESETS/stress-mixed.epr', 'rb').read()
open('$WORK/upload.syx', 'wb').write(bytes([0xF0, 0, 0x21, 0x45, 1, 1]) + d + bytes([0xF7]))"
"$REPO/build/seqsysex" "$client:2" -F000214514080009F7 16 500 > /dev/null 2>&1   # select slot 10
check upload-fragmented bash -c "'$REPO/build/seqsysex' $client:2 '$WORK/upload.syx' 256 8000 | grep -q 'F0 00 21 45 7E 01'"
check same-fragmented cmp "$WORK/card/ctrlv2/p009.epr" "$PRESETS/stress-mixed.epr"

"$REPO/tools/electra_ctl.py" --port "$PORT" quit > /dev/null 2>&1
wait $pid
if [ $failed -eq 0 ]; then echo "PASS alsa (log: $WORK/electra.log)"; else echo "FAIL alsa (log: $WORK/electra.log)"; fi
exit $failed
