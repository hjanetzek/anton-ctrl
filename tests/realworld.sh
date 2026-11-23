#!/usr/bin/env bash
# realworld.sh - community presets in data/ (not in the repository: they
# are third-party), PLAN.md 6 phase 8, docs/fidelity-findings.md. Skipped
# (exit 77) when the files are absent.
#
# For each: the mk2 preset (.epr) and the Lua extracted from the project
# (.eproj, tools/eproj_extract.py) into slot 1, booted with --model mk1 and
# --model mk2. Checked: the preset loads, the firmware keeps running (the
# control port answers, quit ends it with 0); see the table below for
# what each must do beyond that.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/.." && pwd)
ELECTRA=${ELECTRA:-$REPO/build/electra}
PORT=${PORT:-5104}
DATA=${DATA:-"$REPO/data"}   # e.g. another checkout's, from a worktree
WORK=${WORK:-"$HERE/build/realworld"}

# NAME|EPR|RUN: the project, its mk2 preset (empty: made from the project with
# tools/eproj_convert.py - Send LFO is a Mini project, its mk2 download is
# empty), and where its sequencer's run
# control is (control set, x y) with the note-on status its defaults play
# (Euclidean: channel 11, Cartesian: SEQ A on channel 3) - empty for none. Euclidean and Cartesian
# (and Send LFO) have to load without a single Lua error (the mk2 shims,
# docs/mk2-lua-gaps.md), and their sequencers have to play on the internal
# clock: those notes on MIDI 1 (din1) after the run control is touched;
# switched away mid-note at the end, every sounding note must be ended
# (tests/tools/switch_notes.py).
# KNOB: a knob, optionally the cable (default port1), and the start of what
# turning it must send (DrivenByMoss: a relative CC on channel 16 - the DAW
# is not there, the controls are; Acid Machine: FILTER CUTOFF, CC 74 on
# device port 2, channel 3).
# Every project that comes with the editor's own mk2 download is also
# converted with tools/eproj_convert.py and must match it (--compare).
# TAP: the tempo control with a "touch" event for tap tempo (page 1, control
# set 3, knob 7): four taps 400 ms apart must set it to about 150 BPM.
table=(
	"Euclidean 1.2|Euclidean 1.2 mk2.epr|leftBottom 761 527 9A|3"
	"CARTESIAN 1.0|CARTESIAN 1.0 mk2.epr|leftBottom 427 527 92|43"
	"Send LFO|||"
	"DrivenByMoss||||1 BF 0A"
	"Acid Machine v0.9.3.1|Acid Machine v0.9.3.1 mk2.epr|||1 port2 B2 4A"
)
rm -rf "$WORK"; mkdir -p "$WORK"
found=0
failed=0
for row in "${table[@]}"; do
	IFS='|' read -r p epr run tap knob <<< "$row"
	[ -f "$DATA/$p.eproj" ] || continue
	if [ -z "$epr" ]; then
		mkdir -p "$WORK"
		epr="$WORK/${p// /-}.epr"
		"$REPO/tools/eproj_convert.py" "$DATA/$p.eproj" -o "$epr" > /dev/null 2>&1 || continue
	else
		epr="$DATA/$epr"
		[ -f "$epr" ] || continue
		if ! "$REPO/tools/eproj_convert.py" "$DATA/$p.eproj" -o "$WORK/${p// /-}-converted.epr" \
			--compare "$epr" > "$WORK/${p// /-}-convert.out" 2>&1; then
			failed=1
			echo "FAIL $p: eproj_convert differs from the editor's download ($WORK/${p// /-}-convert.out)"
		else
			echo "PASS $p: eproj_convert matches the editor's download"
		fi
	fi
	found=1
	name=${p// /-}
	for model in mk1 mk2; do
		card="$WORK/$name-$model"
		"$REPO/tools/eproj_extract.py" "$DATA/$p.eproj" --epr "$epr" --card "$card" \
			> /dev/null 2>&1
		log="$WORK/$name-$model.log"
		"$ELECTRA" --headless --no-alsa --port "$PORT" --card "$card" --model "$model" > "$log" 2>&1 &
		pid=$!
		for _ in $(seq 50); do
			"$REPO/tools/electra_ctl.py" --port "$PORT" --timeout 0.2 ping > /dev/null 2>&1 && break
			sleep 0.1
		done
		sleep 3
		result=PASS
		# the firmware keeps the first 20 characters of a preset's name
		grep -qF "preset loaded: name='${p:0:20}'" "$log" || result="FAIL (not loaded)"
		"$REPO/tools/electra_ctl.py" --port "$PORT" screenshot "$WORK/$name-$model.png" > /dev/null \
			|| result="FAIL (no answer)"
		playing=""
		if [ -n "$run" ] && [ "$result" = PASS ]; then
			read -r set x y note <<< "$run"
			printf 'button %s\nwait 500\ntouch %s %s 150\nwait 2500\nexpect din1 %s\n' \
				"$set" "$x" "$y" "$note" > "$WORK/$name-run.sim"
			if "$REPO/tools/electra_sim.py" --port "$PORT" "$WORK/$name-run.sim" \
				> "$WORK/$name-$model-run.out" 2>&1; then
				playing=", playing"
			else
				result="FAIL (no notes on MIDI 1 after the run control)"
			fi
		fi
		if [ -n "$knob" ] && [ "$result" = PASS ]; then
			read -r pot cable expected <<< "$knob"
			case $cable in
			port1|port2|ctrl|din1|din2|host1|host2) ;;
			*) expected="$cable $expected"; cable=port1 ;;
			esac
			printf 'wait 500\npot %s 3\nwait 300\nexpect %s %s\n' "$pot" "$cable" "$expected" \
				> "$WORK/$name-knob.sim"
			if "$REPO/tools/electra_sim.py" --port "$PORT" "$WORK/$name-knob.sim" \
				> "$WORK/$name-$model-knob.out" 2>&1; then
				playing="$playing, knob sends $expected"
			else
				result="FAIL (knob $pot sent no $expected)"
			fi
		fi
		if [ -n "$tap" ] && [ "$result" = PASS ]; then
			{
				echo "send ctrl F0 00 21 45 09 0A 00 F7"
				echo "wait 500"
				echo "button leftBottom"
				echo "wait 500"
				for _ in 1 2 3 4; do
					echo "potTouch 7 1"; echo "wait 50"; echo "potTouch 7 0"; echo "wait 350"
				done
				echo "wait 300"
				echo "send ctrl F0 00 21 45 08 0D 'local v = controls.get($tap):getValue():getValue() print(\"tap=\" .. tostring(v >= 140 and v <= 160) .. \" \" .. v)' F7"
				echo "expect ctrl F0 00 21 45 7F 00 ~ tap=true"
			} > "$WORK/$name-tap.sim"
			if "$REPO/tools/electra_sim.py" --port "$PORT" "$WORK/$name-tap.sim" \
				> "$WORK/$name-$model-tap.out" 2>&1; then
				playing="$playing, tap tempo"
			else
				result="FAIL (tap tempo: $(grep -o 'tap=[a-z]* [0-9]*' "$WORK/$name-$model-tap.out" | head -1))"
			fi
		fi
		# a clean preset switch: the sequencer, still playing, switched away
		# mid-note - every sounding note gets its note-off, a clock its Stop
		# (Cartesian ends its notes with schedule.after(), which the switch
		# drops: the context's end sends the note-offs of what it left
		# sounding)
		if [ -n "$run" ] && [ "$result" = PASS ]; then
			if "$REPO/tests/tools/switch_notes.py" --port "$PORT" --play 500 \
				> "$WORK/$name-$model-switch.out" 2>&1; then
				playing="$playing, switched away clean"
				# and back: kept in memory, suspended, it resumes as it was
				# (docs/pinning-performance-plan.md P2) - no reload, playing
				# on (its clock continues)
				read -r set x y note <<< "$run"
				printf 'send ctrl F0 00 21 45 09 08 00 00 F7\nexpect log resume: slot 1 resumed\nwait 2500\nexpect din1 %s\n' \
					"$note" > "$WORK/$name-resume.sim"
				if "$REPO/tools/electra_sim.py" --port "$PORT" "$WORK/$name-resume.sim" \
					> "$WORK/$name-$model-resume.out" 2>&1; then
					playing="$playing, resumed playing"
				else
					result="FAIL (switched back: not resumed playing, $WORK/$name-$model-resume.out)"
				fi
			else
				result="FAIL (switched away: $(tail -1 "$WORK/$name-$model-switch.out"))"
			fi
		fi
		# Cartesian's SEQ OUT device lists "interfaces": ["midiUsbDev"]
		# (docs/mk2-docs-gaps.md A4): parsed, its messages to the USB device
		# port only (tests/interfaces.sim checks the sending)
		if [ "$p" = "CARTESIAN 1.0" ] && [ "$result" = PASS ]; then
			if grep -q 'parseDevice: device 1: interfaces 0x02' "$log"; then
				playing="$playing, SEQ OUT on USB only"
			else
				result="FAIL (SEQ OUT's interfaces not parsed)"
			fi
		fi
		"$REPO/tools/electra_ctl.py" --port "$PORT" quit > /dev/null 2>&1
		wait $pid || result="FAIL (exit $?)"
		errors=$(grep -c ' lua .*error\| lua .*attempt to' "$log")
		if [ "$errors" -gt 0 ] && [ "$result" = PASS ]; then
			result="FAIL ($errors Lua errors)"
		fi
		[ "$result" = PASS ] || failed=1
		echo "$result $p --model $model ($errors Lua errors logged$playing; $log)"
	done
done

# Data pipes (docs/mk2-lua-gaps.md "Data pipes"), in one process: Send LFO
# pinned in slot 2 (--pin 2, a preset context of its own in the background;
# the control port's "lua 2 ..." runs in it) with its pipe named lfo1,
# Euclidean on screen in slot 1 with MOD SLOT 2: Euclidean's subscription to
# bank 1 slot 2 "lfo1" hears the LFO (a full swing within 1.5 s, inside
# -1..1), and its modulation turns that into channel 1's velocity offset.
# Then the clock: Send LFO, SYNC on, follows an external clock sent into
# Port 1 at 125 BPM; its transport.onClock runs without transport.enable()
# (which it never calls), and getBpm says 125.
if [ -f "$DATA/Euclidean 1.2.eproj" ] && [ -f "$DATA/Send LFO.eproj" ] && [ -f "$WORK/Send-LFO.epr" ]; then
	card="$WORK/pipes"
	"$REPO/tools/eproj_extract.py" "$DATA/Euclidean 1.2.eproj" --epr "$DATA/Euclidean 1.2 mk2.epr" \
		--card "$card" > /dev/null 2>&1
	"$REPO/tools/eproj_extract.py" "$DATA/Send LFO.eproj" --epr "$WORK/Send-LFO.epr" \
		--card "$card" --slot 2 > /dev/null 2>&1
	log="$WORK/pipes.log"
	"$ELECTRA" --headless --no-alsa --port "$PORT" --card "$card" --model mk2 --pin 2 \
		> "$log" 2>&1 &
	pid=$!
	for _ in $(seq 100); do
		"$REPO/tools/electra_ctl.py" --port "$PORT" --timeout 0.2 ping > /dev/null 2>&1 && break
		sleep 0.1
	done
	result=PASS
	lua() { echo "send ctrl F0 00 21 45 08 0D '$1' F7"; }
	printf '%s\n' "expect log pin: slot 2 pinned: name='Send LFO'" "wait 1000" \
		'lua 2 controls.get(20):setOverride("lfo1") print("named")' \
		"expect log lua: named" "wait 2500" > "$WORK/pipes-lfo.sim"
	"$REPO/tools/electra_sim.py" --port "$PORT" "$WORK/pipes-lfo.sim" > "$WORK/pipes-lfo.out" 2>&1 \
		|| result="FAIL (Send LFO pinned: not named, $WORK/pipes-lfo.out)"
	printf '%s\n' "expect log preset loaded: name='Euclidean 1.2'" "wait 500" \
		"$(lua 'controls.get(129):getValue():setValue(1) resubscribeMod() print("sub=" .. tostring(modSubBank) .. "," .. tostring(modSubSlot))')" \
		"expect ctrl F0 00 21 45 7F 00 ~ sub=1,2" \
		"$(lua 'lo, hi = 1, -1 probe = schedule.every(20, function() local v = modRawValues[1] if v < lo then lo = v end if v > hi then hi = v end end) print("probing")')" \
		"expect ctrl F0 00 21 45 7F 00 ~ probing" "wait 1500" \
		"$(lua 'schedule.cancel(probe) local ch = channels[1] ch.modDest = MOD_DEST_VELOCITY ch.modDepth = 50 ch.modLfoIndex = 1 applyModulation() local want = math.floor(math.max(-1, math.min(1, modRawValues[1])) * 50 + 0.5) print("lfo=" .. tostring(hi - lo > 1) .. "," .. tostring(lo >= -1 and hi <= 1) .. "," .. tostring(ch.modVelocityOffset == want) .. string.format(" %.2f %.2f %d", lo, hi, ch.modVelocityOffset))')" \
		"expect ctrl F0 00 21 45 7F 00 ~ lfo=true,true,true" > "$WORK/pipes-euclidean.sim"
	if [ "$result" = PASS ] && ! "$REPO/tools/electra_sim.py" --port "$PORT" "$WORK/pipes-euclidean.sim" \
		> "$WORK/pipes-euclidean.out" 2>&1; then
		result="FAIL (Euclidean heard no LFO: $(grep -o 'lfo=[^ ]* [-0-9. ]*' "$log" | tail -1), $WORK/pipes-euclidean.out)"
	fi
	# the clock at 125 BPM, each pulse on its own schedule
	# (tests/tools/send_clock.py, so a loaded machine does not slow it
	# down); judged after 96 pulses, and again after 48 more each time up
	# to three times (getBpm measures the last 24)
	printf '%s\n' 'lua 2 local f = transport.onClock pulses = 0 transport.onClock = function(m) pulses = pulses + 1 f(m) end controls.get(10):getValue():setValue(1) print("sync on")' \
		"expect log lua: sync on" > "$WORK/pipes-sync.sim"
	if [ "$result" = PASS ] && "$REPO/tools/electra_sim.py" --port "$PORT" "$WORK/pipes-sync.sim" \
		> "$WORK/pipes-sync.out" 2>&1; then
		synced=0
		for attempt in 1 2 3; do
			"$REPO/tests/tools/send_clock.py" --port "$PORT" --bpm 125 \
				--pulses $([ $attempt -eq 1 ] && echo 96 || echo 48) >> "$WORK/pipes-sync.out" 2>&1
			printf '%s\n' "lua 2 local b = transport.getBpm() or 0 print(\"sync$attempt=\" .. tostring(pulses >= 60) .. \",\" .. tostring(math.abs(b - 125) < 8) .. string.format(\" %d %.1f\", pulses, b))" \
				"expect log lua: sync$attempt=true,true" > "$WORK/pipes-sync-$attempt.sim"
			if "$REPO/tools/electra_sim.py" --port "$PORT" "$WORK/pipes-sync-$attempt.sim" \
				>> "$WORK/pipes-sync.out" 2>&1; then
				synced=1
				break
			fi
		done
		[ $synced -eq 1 ] \
			|| result="FAIL (Send LFO pinned did not follow the clock: $(grep -o 'sync[0-9]=[^ ]* [0-9. ]*' "$log" | tail -1), $WORK/pipes-sync.out)"
	elif [ "$result" = PASS ]; then
		result="FAIL (Send LFO pinned: no SYNC, $WORK/pipes-sync.out)"
	fi
	"$REPO/tools/electra_ctl.py" --port "$PORT" quit > /dev/null 2>&1
	wait $pid || result="FAIL (exit $?)"
	errors=$(grep -c ' lua .*error\| lua .*attempt to' "$log")
	if [ "$errors" -gt 0 ] && [ "$result" = PASS ]; then
		result="FAIL ($errors Lua errors)"
	fi
	[ "$result" = PASS ] || failed=1
	echo "$result pipes: Send LFO pinned in slot 2 modulates Euclidean, follows the clock, one" \
		"process ($errors Lua errors logged; $(grep -o 'lfo=[^ ]* [-0-9. ]*' "$log" | tail -1);" \
		"$(grep -o 'sync[0-9]=[^ ]* [0-9. ]*' "$log" | tail -1); $log)"
fi
[ $found -eq 1 ] || { echo "SKIP realworld: no presets in data/"; exit 77; }
exit $failed
