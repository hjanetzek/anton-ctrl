#!/usr/bin/env bash
# pipes.sh - data pipes between a preset on screen and a pinned one
# (--pin SLOT:PORT, host/linux/pinned.h; docs/mk2-lua-gaps.md "Data pipes").
#
# The card: tests/fixtures/pipes/receiver in slot 1 (the one on screen),
# sender in slot 2 (pinned: an instance of its own, headless). Checked:
# the sender's ramp reaches the receiver's subscription to bank 1 slot 2
# "ramp", in order and with a sensible time; the receiver's own pipe
# reaches a subscription in the pinned preset (both ways); the pinned
# instance ends with the one that started it.
#
#   PORT=5502 tests/pipes.sh      (uses PORT and PORT+1)
#   ELECTRA=build-asan/electra tests/pipes.sh
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
ELECTRA=${ELECTRA:-$REPO/build/electra}
PORT=${PORT:-5106}
PINNED=$((PORT + 1))
WORK=${WORK:-"$HERE/build/pipes-pinned"}
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0:abort_on_error=1}
cd "$REPO"
rm -rf "$WORK"; mkdir -p "$WORK"
card="$WORK/card"
"$REPO/tools/mkcard.sh" "$card" tests/fixtures/pipes/receiver.epr > /dev/null
python3 -I "$REPO/tools/load_preset.py" tests/fixtures/pipes/sender.epr --card "$card" --slot 2 \
	> /dev/null 2>&1 || { echo "FAIL pipes.sh: cannot load the sender"; exit 1; }

"$ELECTRA" --headless --no-alsa --port "$PORT" --card "$card" --pin "2:$PINNED" \
	> "$WORK/main.log" 2>&1 &
pid=$!
up() {
	for _ in $(seq 100); do
		"$REPO/tools/electra_ctl.py" --port "$1" --timeout 0.2 ping > /dev/null 2>&1 && return 0
		sleep 0.1
	done
	return 1
}
failed=0
fail() { echo "FAIL pipes.sh: $*"; failed=1; }
up "$PORT" || fail "the instance does not answer"
up "$PINNED" || fail "the pinned instance does not answer (port $PINNED)"
child=$(sed -n 's/^host: slot 2 pinned (pid \([0-9]*\),.*/\1/p' "$WORK/main.log" | head -1)

sim() {
	local name=$1 port=$2
	shift 2
	printf '%s\n' "$@" > "$WORK/$name.sim"
	"$REPO/tools/electra_sim.py" --port "$port" "$WORK/$name.sim" > "$WORK/$name.out" 2>&1 \
		|| fail "$name ($WORK/$name.out): $(grep FAIL "$WORK/$name.out" | head -1)"
}
lua() { echo "send ctrl F0 00 21 45 08 0D '$1' F7"; }

if [ $failed -eq 0 ]; then
	sim pinned-setup "$PINNED" \
		"expect log preset loaded: name='PIPE SENDER'" \
		"expect reply pipe list = ^owner 1 2" \
		"$(lua 'back = {} pipe.subscribe(1, 1, "back", function(v, t) back[rawlen(back) + 1] = v end) print("subscribed")')" \
		"expect ctrl F0 00 21 45 7F 00 ~ subscribed"
	sim main "$PORT" \
		"expect log preset loaded: name='PIPE RECEIVER'" \
		"expect reply pipe list = ^owner 1 1" \
		"$(lua 'listen(1, 2, "ramp") print("listening")')" \
		"expect ctrl F0 00 21 45 7F 00 ~ listening" \
		"wait 1000" \
		"$(lua 'local h = heard.ramp local steady = true for i = 2, rawlen(h.values) do local d = (h.values[i] - h.values[i - 1]) % 1 if math.abs(d - 0.01) > 0.001 then steady = false end end local now = schedule.now() print("ramp=" .. tostring(h.count >= 30 and h.count <= 80) .. "," .. tostring(steady) .. "," .. tostring(h.time <= now and h.time >= now - 100) .. " " .. h.count)')" \
		"expect ctrl F0 00 21 45 7F 00 ~ ramp=true,true,true" \
		"$(lua 'local h = pipe.acquire("back") for i = 1, 3 do pipe.send(h, i) end print("sent")')" \
		"expect ctrl F0 00 21 45 7F 00 ~ sent"
	sim pinned-check "$PINNED" \
		"wait 200" \
		"$(lua 'print("back=" .. rawlen(back) .. "," .. table.concat(back, ","))')" \
		"expect ctrl F0 00 21 45 7F 00 ~ back=3,1.0,2.0,3.0"
fi

"$REPO/tools/electra_ctl.py" --port "$PORT" quit > /dev/null 2>&1
wait $pid || fail "exit $?"
if [ -n "$child" ]; then
	for _ in $(seq 50); do
		kill -0 "$child" 2> /dev/null || break
		sleep 0.1
	done
	kill -0 "$child" 2> /dev/null && { fail "the pinned instance $child is still running"; kill "$child"; }
else
	fail "no pinned instance in $WORK/main.log"
fi
errors=$(cat "$WORK/main.log" "$card.pin2.log" 2> /dev/null | grep -c ' lua .*error\| lua .*attempt to')
[ "$errors" -eq 0 ] || fail "$errors Lua errors logged"
grep -q 'ERROR: \(Address\|Thread\|Undefined\)Sanitizer\|runtime error' "$WORK/main.log" "$card.pin2.log" \
	&& fail "a sanitizer report"
[ $failed -eq 0 ] && echo "PASS pipes.sh (a pinned preset's pipe on screen, both ways; $WORK)"
exit $failed
