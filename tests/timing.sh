#!/usr/bin/env bash
# timing.sh - MIDI timing while the main loop is busy repainting (TODO.md R5):
# build/electra on stress-max with its ALSA sequencer client, a page switch
# every SWITCH ms, measured by build/seqtiming (tests/tools/seqtiming.c),
# which stamps each event as it arrives:
#
# - clock: the mk2 internal clock (transport.startClock, with a Lua onClock
#   callback) at 120 BPM to MIDI 1; each pulse's deviation from the ideal
#   grid, at most JITTER_MAX us;
# - latency: a CC into Port 1, forwarded by the router to MIDI 1; at most
#   LATENCY_MAX us (99th percentile).
#
# Skipped (exit 77) without a sequencer. The bounds are for an optimised
# build; an ASan build is slower, so it gets wider ones (ELECTRA with "asan"
# or "tsan" in its path, or set the bounds). Under TSan it is too slow to
# keep them at all, like the other timing-sensitive tests: run it there for
# the race reports only.
# Measured (TODO.md R5, 10 s each, a switch every 40 ms): clock jitter
# 1.7 ms before R5, 0.6 ms after; CC latency p99 1.9 ms before, 0.7 after.
#
#   PORT=5301 tests/timing.sh
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
ELECTRA=${ELECTRA:-$REPO/build/electra}
PORT=${PORT:-5102}
WORK=${WORK:-"$HERE/build/timing"}
SECONDS_EACH=${SECONDS_EACH:-6}
SWITCH=${SWITCH:-40}
case "$ELECTRA" in
*asan* | *tsan*) slow=1 ;;
*) slow=0 ;;
esac
if [ $slow = 1 ]; then
	JITTER_MAX=${JITTER_MAX:-4000}
	LATENCY_MAX=${LATENCY_MAX:-5000}
else
	JITTER_MAX=${JITTER_MAX:-1000}
	LATENCY_MAX=${LATENCY_MAX:-1500}
fi
SEQTIMING="$REPO/build/seqtiming"

skip() { echo "SKIP timing: $*"; exit 77; }
[ -c /dev/snd/seq ] && [ -r /dev/snd/seq ] || skip "no ALSA sequencer (/dev/snd/seq)"
command -v aconnect > /dev/null || skip "no aconnect (alsa-utils)"
if [ ! -x "$SEQTIMING" ] || [ "$HERE/tools/seqtiming.c" -nt "$SEQTIMING" ]; then
	cc -O2 -o "$SEQTIMING" "$HERE/tools/seqtiming.c" -lasound -lm || skip "cannot build seqtiming"
fi

rm -rf "$WORK"; mkdir -p "$WORK"
"$REPO/tools/mkcard.sh" "$WORK/card" stress-max > /dev/null
"$ELECTRA" --headless --port "$PORT" --card "$WORK/card" > "$WORK/electra.log" 2>&1 &
pid=$!
trap 'kill $pid 2> /dev/null' EXIT
for _ in $(seq 100); do
	"$REPO/tools/electra_ctl.py" --port "$PORT" --timeout 0.2 ping > /dev/null 2>&1 && break
	sleep 0.1
done
client=$(aconnect -l | sed -n "s/^client \([0-9]*\): 'Electra Controller' .*pid=$pid\].*/\1/p")
[ -n "$client" ] || { echo "FAIL timing: no sequencer client"; exit 1; }
sleep 1

failed=0
# value KEY LINE
value() { echo "$2" | tr ' ' '\n' | sed -n "s/^$1=//p"; }

# the internal clock, 120 BPM (20.8 ms a pulse), to MIDI 1, with a Lua
# callback for every pulse
lua='pulses = 0 function transport.onClock(m) pulses = pulses + 1 end transport.enable() transport.setClockOutputs({ { interface = 0, port = 0 } }) transport.enableClock() transport.setTempo(120) transport.startClock()'
hex="F0 00 21 45 08 0D $(printf '%s' "$lua" | od -An -tx1 | tr -d '\n') F7"
clock=$("$SEQTIMING" -t "$SECONDS_EACH" -s "$SWITCH" -n 6 -x "$hex" "$client" clock 120)
echo "clock:   $clock"
jitter=$(value jitter_max "$clock")
pulses=$(value pulses "$clock")
expected=$(value expected "$clock")
if [ -z "$jitter" ] || [ "$jitter" -gt "$JITTER_MAX" ]; then
	echo "FAIL clock jitter (${jitter:-?} us, at most $JITTER_MAX)"
	failed=1
elif [ "$pulses" != "$expected" ]; then
	echo "FAIL clock pulses ($pulses, expected $expected)"
	failed=1
else
	echo "ok   clock jitter ($jitter us, at most $JITTER_MAX)"
fi
stop='transport.stopClock() transport.disableClock()'
"$SEQTIMING" -t 0.1 -x "F0 00 21 45 08 0D $(printf '%s' "$stop" | od -An -tx1 | tr -d '\n') F7" \
	"$client" clock 120 > /dev/null 2>&1

# a CC through the router, every 7-9 ms
latency=$("$SEQTIMING" -t "$SECONDS_EACH" -s "$SWITCH" -n 6 "$client" latency 7)
echo "latency: $latency"
p99=$(value p99 "$latency")
lost=$(value lost "$latency")
if [ -z "$p99" ] || [ "$p99" -gt "$LATENCY_MAX" ]; then
	echo "FAIL CC latency (p99 ${p99:-?} us, at most $LATENCY_MAX)"
	failed=1
elif [ "$lost" != 0 ]; then
	echo "FAIL CC latency ($lost lost)"
	failed=1
else
	echo "ok   CC latency (p99 $p99 us, at most $LATENCY_MAX)"
fi

"$REPO/tools/electra_ctl.py" --port "$PORT" tasks > "$WORK/tasks.txt" 2>&1
"$REPO/tools/electra_ctl.py" --port "$PORT" quit > /dev/null 2>&1
wait $pid
exit $failed
