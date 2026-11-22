#!/usr/bin/env bash
# run.sh - the regression scripts (PLAN.md 5): for each tests/*.sim, a fresh
# card from tools/mkcard.sh (the compat presets in slots), build/electra
# headless on its own control port, the script played by
# tools/electra_sim.py, PASS or FAIL. The log of each run is kept next to
# the card in tests/build/NAME.log.
#
#   tests/run.sh [SCRIPT.sim ...]           default: all tests/*.sim
#   ELECTRA=build-asan/electra tests/run.sh another binary
#   EXTRA_OPTIONS="--hires 2" tests/run.sh  more options for every run (the
#                                           1x output must not change)
# "# qt" in the script: the Qt Quick front end (--ui qt) on Qt's offscreen
# platform. A script that needs --hires (tests/hires.sim) or the Qt front
# end on a build without them is SKIPped; when every script is skipped the
# exit status is 77.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
ELECTRA=${ELECTRA:-$REPO/build/electra}
PORT=${PORT:-5100}
WORK=${WORK:-"$HERE/build"}
mkdir -p "$WORK"
# relative paths in the scripts (screenshot FILE) are the repository's
cd "$REPO"
[ $# -gt 0 ] || set -- "$HERE"/*.sim
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0:abort_on_error=1}

failed=0
ran=0
skipped=0
for test in "$@"; do
	name=$(basename "$test" .sim)
	card="$WORK/$name.card"
	# "# card: NAME" in the script puts that preset in slot 1
	first=$(sed -n 's/^# card: *//p' "$test" | head -1)
	"$REPO/tools/mkcard.sh" "$card" $first > /dev/null
	# "# options: ..." in the script: more options for build/electra
	options="$(sed -n 's/^# options: *//p' "$test" | head -1) ${EXTRA_OPTIONS:-}"
	# "# window" in the script: the window mode, on SDL's dummy video
	# driver (no display needed)
	# "# env: VAR=VALUE ..." in the script: more environment for the run
	environment=$(sed -n 's/^# env: *//p' "$test" | head -1)
	if grep -q '^# qt' "$test"; then
		# "# qt": the Qt Quick front end, on Qt's offscreen platform
		env QT_QPA_PLATFORM=${QT_QPA_PLATFORM:-offscreen} $environment "$ELECTRA" --no-alsa --ui qt \
			--port "$PORT" --card "$card" $options > "$WORK/$name.log" 2>&1 &
	elif grep -q '^# window' "$test"; then
		SDL_VIDEODRIVER=${SDL_VIDEODRIVER:-dummy} "$ELECTRA" --no-alsa --port "$PORT" --card "$card" $options \
			> "$WORK/$name.log" 2>&1 &
	else
		"$ELECTRA" --headless --no-alsa --port "$PORT" --card "$card" $options > "$WORK/$name.log" 2>&1 &
	fi
	pid=$!
	# up when the control port answers
	for _ in $(seq 50); do
		"$REPO/tools/electra_ctl.py" --port "$PORT" --timeout 0.2 ping > /dev/null 2>&1 && break
		kill -0 $pid 2> /dev/null || break
		sleep 0.1
	done
	# a build without Qt 6 refuses --hires: the script is skipped, not failed
	if ! kill -0 $pid 2> /dev/null && grep -q 'built without Qt 6\( Quick\)\?: no --' "$WORK/$name.log"; then
		wait $pid
		echo "SKIP $name ($(grep -o 'built without Qt 6[^:]*: no --[a-z]*' "$WORK/$name.log" | head -1))"
		skipped=$((skipped + 1))
		continue
	fi
	ran=$((ran + 1))
	if "$REPO/tools/electra_sim.py" --port "$PORT" "$test" > "$WORK/$name.out"; then
		result=PASS
	else
		result=FAIL
		failed=1
	fi
	"$REPO/tools/electra_ctl.py" --port "$PORT" quit > /dev/null 2>&1
	wait $pid
	status=$?
	if [ $status -ne 0 ]; then
		result="FAIL (exit $status)"
		failed=1
	fi
	echo "$result $name (log: $WORK/$name.log)"
	[ "$result" = PASS ] || sed 's/^/    /' "$WORK/$name.out"
done
# every script skipped: 77, the automake convention for a skipped test
if [ $ran -eq 0 ] && [ $skipped -gt 0 ]; then
	exit 77
fi
exit $failed
