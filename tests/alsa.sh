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
WORK=${WORK:-"$HERE/build/alsa"}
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

# the surface contract (docs/surface-link.md 6b) from an external client:
# rows and the selection set over ALSA, their events back (7E 60, 7E 61,
# origin 1: SysEx), with the control-set events subscribed
SEQ="$REPO/build/seqsysex"
check surface-subscribe bash -c "'$SEQ' $client:2 -F0002145147902F7 16 500 | grep -q 'F0 00 21 45 7E 01'"
check surface-row bash -c "'$SEQ' $client:2 -F0002145095003F7 16 800 | grep -q 'F0 00 21 45 7E 60 03 01 F7'"
check surface-row-read bash -c "'$SEQ' $client:2 -F00021450250F7 16 500 | grep -q 'F0 00 21 45 01 50 03 F7'"
check surface-select bash -c "'$SEQ' $client:2 -F000214514510100F7 16 800 | grep -q 'F0 00 21 45 7E 61 01 00 01 F7'"
check surface-select-nack bash -c "'$SEQ' $client:2 -F000214514516300F7 16 500 | grep -q 'F0 00 21 45 7E 00'"
"$SEQ" "$client:2" -F0002145147900F7 16 300 > /dev/null 2>&1   # unsubscribed again
"$SEQ" "$client:2" -F0002145095001F7 16 300 > /dev/null 2>&1   # row 1 again

# the parameter map dump (02 41) as the cli lists it: CC 7 at 23 on control 1
check parameter-map bash -c "$(declare -f cli); CLI='$CLI' client=$client
	cli parameter-map list > '$WORK/parameter-map.json' && python3 -c \"
import json, sys
d = json.load(open('$WORK/parameter-map.json'))
p = [e for e in d['parameters'] if e['type'] == 'cc7' and e['parameterNumber'] == 7][0]
assert p['midiValue'] == 23 and p['controls'][0]['controlId'] == 1, p
\""
# value-change events (7E 63) in the cli's events listen: subscribed with
# the second flags byte (the cli's --all sends the first byte only, which
# leaves the value changes on), then two knob turns and incoming MIDI
check events-subscribe bash -c "$(declare -f cli); CLI='$CLI' client=$client
	cli raw --bytes 'F0 00 21 45 14 79 00 01 F7'"
(cli events listen --duration 3 > "$WORK/events.out" 2>&1 &)
sleep 1
"$REPO/tools/electra_ctl.py" --port "$PORT" pot 1 2 > /dev/null
sleep 0.3
"$REPO/tools/electra_ctl.py" --port "$PORT" vmidi send port1 B0 07 40 > /dev/null
sleep 2.5
check events-listen bash -c "python3 -c \"
import re
t = open('$WORK/events.out').read()
values = [bytes(int(x, 16) for x in m.split()).decode() for m in re.findall(r'0x7e/0x63 payload=([0-9A-F ]+)', t)]
assert any('\\\"origin\\\":\\\"internal\\\"' in v for v in values), t
assert any('\\\"value\\\":64' in v and 'midi' in v for v in values), t
\""

# the generic provider (docs/surface-link.md 6c) from an external client:
# the page view (02 52 -> 01 52), whole and parseable, with knob 1 driving
# control 1; then knob 1 turned 8 steps (14 53): the ACK, and the value
# change (still subscribed from events-subscribe) with its text
check surface-view bash -c "'$SEQ' $client:2 -F00021450252F7 16 1500 > '$WORK/surface-view.hex' && python3 -c \"
import json
t = open('$WORK/surface-view.hex').read()
m = [l for l in t.splitlines() if l.startswith('F0 00 21 45 01 52')][0]
b = bytes(int(x, 16) for x in m.split())
d = json.loads(b[6:-1].decode())
k = d['knobs'][0]
assert k['potId'] == 1 and k['controlId'] == 1, k
c = [c for c in d['controls'] if c['id'] == 1][0]
assert c['inputs'][0]['potId'] == 1 and c['values'][0]['message']['parameterNumber'] == 7, c
print(len(d['controls']), 'controls,', len(b), 'bytes')
\""
check surface-knob bash -c "'$SEQ' $client:2 -F0002145145301080000F7 16 800 > '$WORK/surface-knob.hex' && python3 -c \"
t = open('$WORK/surface-knob.hex').read().splitlines()
assert any(l.startswith('F0 00 21 45 7E 01') for l in t), t
v = [bytes(int(x, 16) for x in l.split()[6:-1]).decode() for l in t if l.startswith('F0 00 21 45 7E 63')]
assert any('\\\"controlId\\\":1,' in e and '\\\"text\\\":' in e for e in v), t
print(v)
\""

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
# its parameter map: one reply of tens of kilobytes, whole and parseable
check parameter-map-large bash -c "$(declare -f cli); CLI='$CLI' client=$client
	cli --timeout 10000 parameter-map list > '$WORK/parameter-map-large.json' && python3 -c \"
import json
d = json.load(open('$WORK/parameter-map-large.json'))
assert d['projectId'] == 'stress-mixed' and len(d['parameters']) > 100, len(d['parameters'])
print(len(d['parameters']), 'parameters,', len(open('$WORK/parameter-map-large.json').read()), 'bytes')
\""
"$REPO/tools/electra_ctl.py" --port "$PORT" screenshot "$WORK/slot9.png" > /dev/null

# a broken preset (not whole JSON) is refused, by the legacy upload and by a
# staged commit alike, and what was in the slot stays
printf '{"version":2,"name":"BROKEN","pages":[{"id":1,"name":"P"}],"controls":[' > "$WORK/broken.epr"
check refused-legacy bash -c "$(declare -f cli); CLI='$CLI' client=$client
	cli preset set-slot -b 0 -s 6 && ! cli preset upload '$WORK/broken.epr'"
check kept-legacy cmp "$WORK/card/ctrlv2/p006.epr" "$PRESETS/compat.epr"
check refused-staged bash -c "$(declare -f cli); CLI='$CLI' client=$client
	! cli files upload --location slots --type preset --bank 0 --slot 8 --no-progress '$WORK/broken.epr'"
check kept-staged cmp "$WORK/card/ctrlv2/p008.epr" "$PRESETS/stress-mixed.epr"
check refused-logged waitlog "not valid JSON"
# a performance by Transfer upload (type performance, docs/pinning-
# performance-plan.md P3) into slot 9, the loaded one: stored beside its
# preset and read again
printf '%s' '{"version":1,"references":[{"controlSetId":1,"potId":1,"controlId":1}]}' > "$WORK/perf.json"
check upload-performance bash -c "$(declare -f cli); CLI='$CLI' client=$client
	cli files upload --location slots --type performance --bank 0 --slot 8 --no-progress '$WORK/perf.json'"
check same-performance cmp "$WORK/card/ctrlv2/p008.prf" "$WORK/perf.json"
check performance-loaded waitlog "performance: loaded: 1 references, 0 groups"

# the same preset as one legacy upload message (01 01, 150 KB) in 256-byte
# sequencer events, as a kernel MIDI client delivers it: it reaches the
# CTRL upload path as ordered USB packets. Paced at 200 us a fragment
# (1.3 MB/s, more than a USB MIDI device moves): a burst can overflow a
# user client's input pool, and then the kernel drops all that is queued.
python3 -c "
d = open('$PRESETS/stress-mixed.epr', 'rb').read()
open('$WORK/upload.syx', 'wb').write(bytes([0xF0, 0, 0x21, 0x45, 1, 1]) + d + bytes([0xF7]))"
"$REPO/build/seqsysex" "$client:2" -F000214514080009F7 16 500 > /dev/null 2>&1   # select slot 10
check upload-fragmented bash -c "'$REPO/build/seqsysex' $client:2 '$WORK/upload.syx' 256 8000 200 | grep -q 'F0 00 21 45 7E 01'"
check same-fragmented cmp "$WORK/card/ctrlv2/p009.epr" "$PRESETS/stress-mixed.epr"

# unpaced, as Chrome's ALSA Web MIDI backend sends (an encoder of 256 bytes,
# snd_seq_event_output_direct, results ignored): 400 KB in one burst straight
# into CTRL. Before the input thread only drained (no work between reads),
# about 150 KB got through; the rest overran the 2000-cell input pool.
python3 -c "
import json
d = json.load(open('$PRESETS/stress-mixed.epr'))
s = json.dumps(d, separators=(',', ':'))
while len(s) < 400 * 1024:
    d['controls'].append(dict(d['controls'][len(d['controls']) % 96], id=len(d['controls']) + 1,
                              pageId=12, visible=False))
    s = json.dumps(d, separators=(',', ':'))
open('$WORK/big.epr', 'w').write(s)
open('$WORK/big.syx', 'wb').write(bytes([0xF0, 0, 0x21, 0x45, 1, 1]) + s.encode() + bytes([0xF7]))"
"$REPO/build/seqsysex" "$client:2" -F00021451408000AF7 16 500 > /dev/null 2>&1   # select slot 11
check upload-unpaced bash -c "'$REPO/build/seqsysex' $client:2 '$WORK/big.syx' -256 15000 | grep -q 'F0 00 21 45 7E 01'"
check same-unpaced cmp "$WORK/card/ctrlv2/p010.epr" "$WORK/big.epr"
check no-overrun bash -c "! grep -q 'ALSA input overrun' '$WORK/electra.log'"

"$REPO/tools/electra_ctl.py" --port "$PORT" quit > /dev/null 2>&1
wait $pid

# --- the USB host sockets with real ALSA clients (phase 6) ---
# aseqdump as the device in socket 1 (it takes what the firmware sends),
# seqsysex as the one in socket 2 (it sends a CC); both plugged in after
# the start, so found through the sequencer's announcements
"$REPO/tools/mkcard.sh" "$WORK/card2" > /dev/null
"$ELECTRA" --headless --port "$PORT" --card "$WORK/card2" --usb-host "aseqdump,seqsysex" \
	> "$WORK/usbhost.log" 2>&1 &
pid=$!
for _ in $(seq 50); do
	"$REPO/tools/electra_ctl.py" --port "$PORT" --timeout 0.2 ping > /dev/null 2>&1 && break
	sleep 0.1
done
aseqdump > "$WORK/usbhost-aseqdump.out" 2>&1 &
dump=$!
waitusb() { for _ in $(seq 100); do grep -qE "$1" "$WORK/usbhost.log" && return 0; sleep 0.1; done; return 1; }
check usb-attach waitusb "scanUSBHost: device MIDI1 0:0: connected"
check usb-product waitusb "Assigning new MIDI1 device to midiBus 0: aseqdump"
client=$(aconnect -l | sed -n "s/^client \([0-9]*\): 'Electra Controller' .*pid=$pid\].*/\1/p")
check usb-list bash -c "'$REPO/build/seqsysex' $client:2 -F00021450210F7 16 800 | python3 -c 'import sys; print(bytes(int(x, 16) for x in sys.stdin.read().split()))' | grep -q 'product.:.aseqdump'"
"$REPO/tools/electra_ctl.py" --port "$PORT" pot 1 10 > /dev/null
sleep 0.5
check usb-out grep -qE 'Control change +0, controller 7, value 23' "$WORK/usbhost-aseqdump.out"
# seqsysex plugged in: socket 2; after 3 s (the firmware scans every 2 s) a
# CC 7 = 64 from it moves the CC7 control
"$REPO/build/seqsysex" - -B00740 16 500 0 3000 > /dev/null 2>&1
check usb-in waitusb "processMidi: Control change midi message: parameter=7, value=64"
check usb-attach2 grep -q "device MIDI2 0:0: connected" "$WORK/usbhost.log"
# unplugged again (seqsysex has exited): the socket is free
check usb-detach waitusb "device MIDI2 0:0: disconnected"
kill $dump 2> /dev/null
"$REPO/tools/electra_ctl.py" --port "$PORT" quit > /dev/null 2>&1
wait $pid

# --- the default model, mk2: electraone info reports it ---
"$REPO/tools/mkcard.sh" "$WORK/card3" > /dev/null
"$ELECTRA" --headless --port "$PORT" --card "$WORK/card3" > "$WORK/model.log" 2>&1 &
pid=$!
for _ in $(seq 50); do
	"$REPO/tools/electra_ctl.py" --port "$PORT" --timeout 0.2 ping > /dev/null 2>&1 && break
	sleep 0.1
done
client=$(aconnect -l | sed -n "s/^client \([0-9]*\): 'Electra Controller' .*pid=$pid\].*/\1/p")
check model-mk2 bash -c "$(declare -f cli); CLI='$CLI' client=$client; cli info | grep -q '\"model\":\"mk2\",\"modelNum\":2'"
"$REPO/tools/electra_ctl.py" --port "$PORT" quit > /dev/null 2>&1
wait $pid

# --- Midi Through, connected both ways (--through): the browser's case ---
# The firmware's own output comes back through Midi Through into CTRL: the
# reply to a request lands inside the preset upload that follows it, unless
# the host drops its echoes. An info request, then 110 KB unpaced, as Chrome
# sends. Midi Through is shared: skipped when another client is connected to
# it (a browser would receive all this), unless ALSA_THROUGH=1.
through=$(aconnect -l | sed -n "s/^client \([0-9]*\): 'Midi Through' .*/\1/p")
others=0
[ -n "$through" ] && others=$(aconnect -l | sed -n "/^client $through:/,/^client [0-9]*: '[^M]/p" | grep -c 'Connect')
if [ -z "$through" ]; then
	echo "skip through (no Midi Through)"
elif [ "$others" -gt 0 ] && [ "${ALSA_THROUGH:-0}" != 1 ]; then
	echo "skip through (Midi Through is in use by another client; ALSA_THROUGH=1 runs it anyway)"
else
	"$REPO/tools/mkcard.sh" "$WORK/card4" > /dev/null
	"$ELECTRA" --headless --port "$PORT" --card "$WORK/card4" --through > "$WORK/through.log" 2>&1 &
	pid=$!
	for _ in $(seq 50); do
		"$REPO/tools/electra_ctl.py" --port "$PORT" --timeout 0.2 ping > /dev/null 2>&1 && break
		sleep 0.1
	done
	sleep 1
	python3 -c "
import json
p = json.load(open('$PRESETS/stress-mixed.epr'))
while len(json.dumps(p, separators=(',', ':'))) > 110 * 1024:
    p['controls'].pop()
s = json.dumps(p, separators=(',', ':')).encode()
open('$WORK/through.epr', 'wb').write(s)
open('$WORK/through.syx', 'wb').write(bytes.fromhex('F0002145027FF7') + bytes([0xF0, 0, 0x21, 0x45, 1, 1]) + s + bytes([0xF7]))"
	check through-echo grep -q 'connected both ways with Midi Through' "$WORK/through.log"
	"$REPO/build/seqsysex" "$through:0" "$WORK/through.syx" -256 3000 > /dev/null 2>&1
	for _ in $(seq 60); do
		sed -n '/transfer initiated/,$p' "$WORK/through.log" | grep -q 'preset loaded\|parsing failed' && break
		sleep 0.25
	done
	check through-unpaced cmp "$WORK/card4/ctrlv2/p000.epr" "$WORK/through.epr"
	"$REPO/tools/electra_ctl.py" --port "$PORT" quit > /dev/null 2>&1
	wait $pid
fi

if [ $failed -eq 0 ]; then echo "PASS alsa (log: $WORK/electra.log)"; else echo "FAIL alsa (log: $WORK/electra.log)"; fi
exit $failed
