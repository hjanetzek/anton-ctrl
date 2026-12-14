#!/bin/sh
usage_text='vm-test.sh - the test suites in a throwaway QEMU VM of zynthian on Nura (postmarketOS /
Alpine edge, musl, x86_64 under KVM): the libc and the packages the devices run, to catch musl
and Alpine problems before nura-builds does. Local only (needs zynthian-ui'"'"'s base VM on this
machine); not for GitHub CI. README "Testing in a Nura VM".

Usage: tools/vm-test.sh [options] [SUITE...]

  --build       build this tree in the VM and run the suites on that build (the default)
  --apk [FILE]  install anton-ctrl in the VM: the published package from nura-builds'"'"' apk
                repository, or FILE (a local .apk, --allow-untrusted); the library suites then
                run against /usr/lib/libanton.so.1 (and the AntonWidget module of the package).
                With --build as well: both, the build'"'"'s suites first. FILE must come with a
                path (./x.apk) or end in .apk
  --apk-tests REF|tree
                the tests for --apk: those of REF, or this tree'"'"'s as it is (tree). Default: the
                package'"'"'s own commit, found by the commit time in its version (nura-builds:
                <pkgver>_git<YYYYmmddHHMMSS, UTC>; git fetch when it is newer than this clone)
  --data        also sync data/ (the community presets; local runs only: they are never
                published, and nothing here commits them anywhere)
  --keep        leave the VM running at the end (for debugging; remove it with
                $ZYNTHIAN_UI_DIR/tools/vm_new.sh rm NAME). Default: removed at the end,
                also on a failure or Ctrl-C
  --memlock-default
                keep the VM'"'"'s memlock limit (8 MB) for the suites; default unlimited: jackd2'"'"'s
                libjack says "Cannot lock down ... memory area" on stderr below what it needs,
                which anton_test.py'"'"'s quiet-library check counts against the library
  --name NAME   the VM'"'"'s name under $ZYN_VM_BASE (default anton-vmtest-PID)
  -c CPUS       virtual CPUs (default 4)
  --all         every suite (the default set leaves out run, presetfiles and fuzz: the Alpine job of CI
                runs those on every push)
  --no-ccache   build without the shared ccache (default: build-vm/ccache on this machine,
                synced into the VM before the build and back after it)
  -m MEM        memory (default 4G)
  -o DIR        the logs (default build-vm/NAME in this tree)
  -h            this text

SUITE: run (tests/run.sh), anton, anton-jack, modulation, pattern, presets, widget, presetfiles,
fuzz, engine, jack, grid (default: the quick set, all but run, presetfiles and fuzz; --all: all
of them; with --apk only: anton, anton-jack, modulation,
pattern, presets, grid, widget-lib). The JACK suites run on a private dummy jackd in the VM
(jackd --no-realtime -n NAME -d dummy -r48000 -p256: the values attached, musl'"'"'s getopt
misparses separate ones), JACK_DEFAULT_SERVER set for them.

Environment:
  ZYNTHIAN_UI_DIR   zynthian-ui checkout with tools/vm_new.sh and tools/test_vm.sh
                    (default ~/bastel/github/zynthian-ui); its scripts are only called
  ZYNTHIAN_UI_REF   a ref of that checkout to take the tools from (git archive into a
                    temporary directory) instead of its working tree
  ZYN_VM_BASE       the VM directory (zynthian-ui'"'"'s; default /mnt/ssd860/qemu)

Exit status: 0 when every suite passed or skipped, 1 when one failed, 2 on a setup error.'
set -eu

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
usage() { printf '%s\n' "$usage_text"; exit "${1:-0}"; }
die() { echo "vm-test.sh: $*" >&2; exit 2; }

do_build=0 do_apk=0 apk_file='' apk_tests='' sync_data=0 keep=0 name='' cpus=4 mem=4G out='' memlock=1 all=0 ccache=1
while [ $# -gt 0 ]; do
	case $1 in
		--build) do_build=1 ;;
		--apk)
			do_apk=1
			case ${2:-} in */* | *.apk) apk_file=$2; shift ;; esac
			;;
		--apk-tests) apk_tests=$2; shift ;;
		--data) sync_data=1 ;;
		--keep) keep=1 ;;
		--memlock-default) memlock=0 ;;
		--all) all=1 ;;
		--no-ccache) ccache=0 ;;
		--name) name=$2; shift ;;
		-c) cpus=$2; shift ;;
		-m) mem=$2; shift ;;
		-o) out=$2; shift ;;
		-h | --help) usage ;;
		-*) usage 1 ;;
		*) break ;;
	esac
	shift
done
[ $do_apk = 1 ] || do_build=1
[ -z "$apk_file" ] || [ -f "$apk_file" ] || die "no $apk_file"
[ -z "$apk_file" ] || apk_file=$(cd "$(dirname "$apk_file")" && pwd)/$(basename "$apk_file")

build_suites="run anton anton-jack modulation pattern presets widget presetfiles fuzz engine jack grid"
# the quick set: what needs a real Nura system (JACK, PySide6, the libc at run time); the
# sims, the preset files and the fuzz replay run in the CI's Alpine container on every push
quick_suites="anton anton-jack modulation pattern presets widget engine jack grid"
apk_suites="anton anton-jack modulation pattern presets grid widget-lib"
suites="$*"
if [ -z "$suites" ]; then
	suites=
	if [ $do_build = 1 ]; then
		if [ $all = 1 ]; then suites=$build_suites; else suites=$quick_suites; fi
	fi
	[ $do_apk = 0 ] || suites="${suites:+$suites }$(echo "$apk_suites" | sed 's/[a-z][a-z-]*/apk-&/g')"
elif [ $do_apk = 1 ]; then
	# named suites with --apk: the library ones against the package as well
	more=
	for s in $suites; do
		case " $apk_suites " in *" $s "*) more="$more apk-$s" ;; esac
	done
	[ $do_build = 1 ] || suites=
	suites="${suites:+$suites }$more"
fi
for s in $suites; do
	case " $build_suites $(echo "$apk_suites" | sed 's/[a-z][a-z-]*/apk-&/g') " in
		*" $s "*) ;;
		*) die "unknown suite $s (tools/vm-test.sh -h)" ;;
	esac
done

# zynthian-ui's VM tools (only called, never changed)
zui=${ZYNTHIAN_UI_DIR:-$HOME/bastel/github/zynthian-ui}
[ -x "$zui/tools/vm_new.sh" ] && [ -x "$zui/tools/test_vm.sh" ] ||
	die "no zynthian-ui VM tools in $zui (ZYNTHIAN_UI_DIR)"
tmp=$(mktemp -d)
# The VM goes at the end, also on a failure or Ctrl-C, unless --keep
created=0
cleanup() {
	status=$?
	trap - EXIT INT TERM HUP
	if [ $created = 1 ]; then
		if [ $keep = 1 ]; then
			echo "== kept: $name (ssh: $ztools/vm_new.sh ssh $name; remove: $ztools/vm_new.sh rm $name)"
		else
			"$ztools/vm_new.sh" rm "$name" > /dev/null 2>&1 || "$ztools/vm_new.sh" rm "$name" || true
			echo "== removed $name"
		fi
	fi
	rm -rf "$tmp"
	exit $status
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP
ztools=$zui/tools
if [ -n "${ZYNTHIAN_UI_REF:-}" ]; then
	git -C "$zui" archive "$ZYNTHIAN_UI_REF" tools | tar -x -C "$tmp" || die "no tools at $ZYNTHIAN_UI_REF in $zui"
	ztools=$tmp/tools
fi
export ZYN_VM_BASE=${ZYN_VM_BASE:-/mnt/ssd860/qemu}
[ -e "$ZYN_VM_BASE/base/base-current" ] || die "no base VM ($ZYN_VM_BASE/base/base-current: zynthian-ui's tools/vm_base.sh create)"

name=${name:-anton-vmtest-$$}
vmdir=$ZYN_VM_BASE/$name
[ ! -e "$vmdir" ] || die "$vmdir exists (another --name, or $ztools/vm_new.sh rm $name)"
out=${out:-$repo/build-vm/$name}
mkdir -p "$out"
out=$(cd "$out" && pwd)
t_start=$(date +%s)


step() { echo "== $* ($(( $(date +%s) - t_start )) s)"; }

step "the VM $name ($cpus vCPUs, $mem; overlay of $(basename "$(readlink -f "$ZYN_VM_BASE/base/base-current")"))"
created=1
"$ztools/vm_new.sh" -c "$cpus" -m "$mem" -A none "$name" > "$out/vm_new.log" 2>&1 ||
	{ cat "$out/vm_new.log" >&2; die "vm_new.sh failed"; }
port=$("$ztools/vm_new.sh" port "$name")
ssh_opts="-o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=10 -o ServerAliveInterval=30"
# shellcheck disable=SC2086
vm() { ssh $ssh_opts -p "$port" user@127.0.0.1 "$@"; }

# zynthian-ui's test VM setup (test_vm.sh setup on this overlay): the kiosk session off, the test
# packages, jackd from Alpine's jack in /opt/jack with its libjack first in musl's library path
# (it conflicts with pipewire-jack), the /usr/local/bin/jackd wrapper (attaches separate driver
# option values for musl's getopt), a dummy jackd checked
step "test_vm.sh setup (the kiosk off, jackd in /opt/jack)"
"$ztools/test_vm.sh" -d "$vmdir" setup > "$out/setup.log" 2>&1 ||
	{ tail -n 20 "$out/setup.log" >&2; die "test_vm.sh setup failed (log: $out/setup.log)"; }

# The build dependencies: packaging/alpine/APKBUILD's makedepends, and what the tests and the
# window need besides (Qt SVG for --hires, bash for the shell tests, bc, linux-headers)
makedepends=$(sed -n 's/^makedepends="\(.*\)"/\1/p' "$repo/packaging/alpine/APKBUILD")
[ -n "$makedepends" ] || die "no makedepends in packaging/alpine/APKBUILD"
packages="python3 bash bc rsync"
[ $do_build = 0 ] || packages="$packages $makedepends qt6-qtsvg-dev linux-headers git"
[ $do_build = 0 ] || [ $ccache = 0 ] || packages="$packages ccache"
step "apk add $packages"
vm "sudo apk add -q $packages" > "$out/apk.log" 2>&1 ||
	{ tail -n 20 "$out/apk.log" >&2; die "apk add failed (log: $out/apk.log)"; }

if [ $do_build = 1 ]; then
	# The tree as it is (uncommitted changes too), without .git, the build directories and data/
	step "sync $repo -> VM:~/anton-ctrl$([ $sync_data = 0 ] || echo ' (with data/)')"
	rsync -a --delete -e "ssh $ssh_opts -p $port" --exclude=/.git --exclude='/build/' \
		--exclude='/build-*/' --exclude=/tests/build/ --exclude=__pycache__ \
		--exclude=/compile_commands.json --exclude=/data "$repo/" user@127.0.0.1:anton-ctrl/
	if [ $sync_data = 1 ] && [ -e "$repo/data" ]; then
		# data/ may be a link (to another checkout's): its contents
		rsync -a --delete -e "ssh $ssh_opts -p $port" "$repo/data/" user@127.0.0.1:anton-ctrl/data/
	fi
	# Qt 6 (6.12 in the image: the window, --hires and the AntonWidget module) when its headers
	# are there, else HIRES=OFF as the package
	# A ccache shared by the VMs: build-vm/ccache here, synced in before the build and back
	# after it (the tree's path in the VM is always ~/anton-ctrl, so the entries match)
	launcher=
	if [ $ccache = 1 ]; then
		mkdir -p "$repo/build-vm/ccache"
		rsync -a -e "ssh $ssh_opts -p $port" "$repo/build-vm/ccache/" user@127.0.0.1:ccache/
		launcher='-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache'
	fi
	step "build (cmake, ninja$([ $ccache = 0 ] || echo ', ccache'))"
	if ! vm "cd anton-ctrl && set -e
		export CCACHE_DIR=\$HOME/ccache CCACHE_MAXSIZE=2G
		hires=OFF; [ -f /usr/lib/cmake/Qt6Quick/Qt6QuickConfig.cmake ] && hires=ON
		echo HIRES=\$hires
		cmake -S . -B build -G Ninja -DHIRES=\$hires $launcher
		cmake --build build
		[ -z '$launcher' ] || ccache -s | grep -iE 'hits|misses' || true" > "$out/build.log" 2>&1; then
		tail -n 30 "$out/build.log" >&2
		die "the build failed (log: $out/build.log)"
	fi
	if [ $ccache = 1 ]; then
		rsync -a --delete -e "ssh $ssh_opts -p $port" user@127.0.0.1:ccache/ "$repo/build-vm/ccache/"
		grep -iE 'hits|misses' "$out/build.log" | head -n 3 || true
	fi
	grep -E '^HIRES=|warning:' "$out/build.log" | sort | uniq -c | sort -rn | head -n 10 || true
fi

if [ $do_apk = 1 ]; then
	if [ -n "$apk_file" ]; then
		step "apk add --allow-untrusted $(basename "$apk_file")"
		scp $ssh_opts -P "$port" -q "$apk_file" user@127.0.0.1:/tmp/ || die "scp failed"
		vm "sudo apk add -q --allow-untrusted /tmp/$(basename "$apk_file")" >> "$out/apk.log" 2>&1 ||
			{ tail -n 20 "$out/apk.log" >&2; die "apk add failed"; }
	else
		step "apk add anton-ctrl (nura-builds)"
		vm 'sudo apk add -q anton-ctrl' >> "$out/apk.log" 2>&1 ||
			{ tail -n 20 "$out/apk.log" >&2; die "apk add anton-ctrl failed"; }
	fi
	vm 'apk info -v 2>/dev/null | grep "^anton-ctrl"; ls -l /usr/lib/libanton.so*' | tee "$out/apk-installed.txt"
	# The tests of the package's own commit (they match its API: the tree's may need newer
	# symbols): nura-builds' version is <pkgver>_git<the commit's time, UTC>, found among this
	# repository's commits (git fetch when the package is newer than them), or --apk-tests
	pkgver=$(vm 'apk info -v 2>/dev/null' | sed -n 's/^anton-ctrl-\([0-9].*\)-r[0-9]*$/\1/p' | head -n 1)
	if [ -z "$apk_tests" ]; then
		stamp=$(echo "$pkgver" | sed -n 's/.*_git\([0-9]\{14\}\)$/\1/p')
		[ -n "$stamp" ] || die "anton-ctrl $pkgver: no _git<time> in its version (--apk-tests REF)"
		apk_tests=$(TZ=UTC git -C "$repo" log --all --date=format-local:%Y%m%d%H%M%S \
			--format='%H %cd' | awk -v s="$stamp" '$2 == s { print $1; exit }')
		[ -n "$apk_tests" ] ||
			die "anton-ctrl $pkgver: no commit of $stamp (UTC) here (git fetch; or --apk-tests REF|tree)"
	fi
	if [ "$apk_tests" = tree ]; then
		step "sync the tests of $repo -> VM:~/anton-pkg (anton-ctrl $pkgver)"
		rsync -a --delete -e "ssh $ssh_opts -p $port" --exclude=/.git --exclude='/build/' \
			--exclude='/build-*/' --exclude=/tests/build/ --exclude=__pycache__ --exclude=/data \
			--exclude=/firmware-mk1 "$repo/" user@127.0.0.1:anton-pkg/
	else
		step "the tests of $(git -C "$repo" log -1 --format='%h (%ci)' "$apk_tests") -> VM:~/anton-pkg (anton-ctrl $pkgver)"
		# shellcheck disable=SC2046 # the paths that commit has
		git -C "$repo" archive "$apk_tests" $(git -C "$repo" ls-tree --name-only "$apk_tests" |
			grep -x -E 'tests|zynlibs|tools|presets') |
			vm 'rm -rf anton-pkg && mkdir anton-pkg && tar -x -C anton-pkg' || die "git archive $apk_tests failed"
	fi
	[ $sync_data = 0 ] || [ ! -e "$repo/data" ] ||
		rsync -a --delete -e "ssh $ssh_opts -p $port" "$repo/data/" user@127.0.0.1:anton-pkg/data/
fi

# SUITE -> the command in ~/anton-ctrl (exit 77 or only SKIP: skipped)
lib=/usr/lib/libanton.so.1
apk_command() {
	echo "cd ~/anton-pkg && { test -x $1 || { echo 'SKIP: no $1 at the package'\''s commit'; exit 77; }; } && ANTON_LIB=$lib $*"
}
command_of() {
	case $1 in
		run) echo 'tests/run.sh' ;;
		anton) echo 'tests/anton_test.py' ;;
		anton-jack) echo 'tests/anton_test.py --jack' ;;
		modulation) echo 'tests/modulation_test.py --jack' ;;
		pattern) echo 'tests/pattern_test.py --jack' ;;
		presets) echo 'tests/presets_test.py --jack' ;;
		widget) echo 'python3 -c "import PySide6.QtQuick" && test -d build/qml/AntonWidget || { echo "SKIP: no PySide6 or no build/qml/AntonWidget (Qt 6.12 Quick)"; exit 77; }; tests/widget_test.py' ;;
		presetfiles) echo 'tests/presetfiles_test.sh' ;;
		fuzz) echo 'tests/fuzz_replay.sh' ;;
		engine) echo 'tests/engine_test.py' ;;
		jack) echo 'tests/jack_test.py' ;;
		grid) echo 'tests/grid_fixtures_test.py' ;;
		# (the package's suites in ~/anton-pkg, with the tests of its commit; a test that commit
		# doesn't have yet is skipped)
		apk-anton) apk_command tests/anton_test.py --lib $lib ;;
		apk-anton-jack) apk_command tests/anton_test.py --lib $lib --jack ;;
		apk-modulation) apk_command tests/modulation_test.py --lib $lib --jack ;;
		apk-pattern) apk_command tests/pattern_test.py --lib $lib --jack ;;
		apk-presets) apk_command tests/presets_test.py --lib $lib --jack ;;
		apk-grid) apk_command tests/grid_fixtures_test.py --lib $lib ;;
		# the package's AntonWidget module in PySide6 (widget_test.py's module check; its frames
		# need build/anton --hires, which the package doesn't ship)
		apk-widget-lib) echo 'cd ~/anton-pkg && test -d /usr/lib/zynthian/qml/AntonWidget || { echo "SKIP: no /usr/lib/zynthian/qml/AntonWidget in the package"; exit 77; }; tests/widget_test.py --plugin-only --qml /usr/lib/zynthian/qml' ;;
	esac
}

# The suites run in one SSH session with their jackd (the VM's logind ends a session's
# processes with it): vm-test.sh writes the runner and the list, the runner prints a
# RESULT line per suite and keeps each one's log in ~/vmtest-logs
server=anton_vmtest
suites_file=$tmp/suites
: > "$suites_file"
for s in $suites; do printf '%s\t%s\n' "$s" "$(command_of "$s")" >> "$suites_file"; done
cat > "$tmp/runner.sh" <<'RUNNER'
#!/bin/sh
# tools/vm-test.sh's runner in the VM: SERVER MEMLOCK(1/0); the suites on stdin, NAME<TAB>COMMAND
server=$1 memlock=$2
logs=$HOME/vmtest-logs
rm -rf "$logs"; mkdir -p "$logs"
list=$(cat)
cd "$HOME/anton-ctrl" 2> /dev/null || cd "$HOME/anton-pkg" || exit 2
# jackd2's libjack mlock()s its shared memory and, where the limit is too small (8 MB here),
# says so on stderr ("Cannot lock down ... memory area"); the library's quiet checks see that
# line. Unlimited as on a machine set up for audio (limits.d), unless --memlock-default
if [ "$memlock" = 1 ]; then
	sudo prlimit --pid $$ --memlock=unlimited:unlimited || echo "warning: prlimit failed" >&2
fi
echo "memlock: $(ulimit -l)"
# a private dummy jackd: the wrapper (/usr/local/bin/jackd, zynthian-ui's test_vm.sh) sets
# JACK_DRIVER_DIR; the driver's values attached (-r48000 -p256): musl's getopt misparses
# separate ones
/usr/local/bin/jackd --no-realtime -n "$server" -d dummy -r48000 -p256 > "$logs/jackd.log" 2>&1 < /dev/null &
jackd_pid=$!
trap 'kill $jackd_pid 2>/dev/null; wait $jackd_pid 2>/dev/null' EXIT
# up when a client opens on it at 48000 Hz, 256 frames (JACK-Client in the test venv)
JACK_SERVER=$server timeout 60 "$HOME/zyntest-venv/bin/python3" -c '
import os, time, jack
jack.set_error_function(lambda msg: None)
for _ in range(200):
    try:
        c = jack.Client("probe", servername=os.environ["JACK_SERVER"], no_start_server=True)
        break
    except jack.JackError:
        time.sleep(0.05)
else:
    raise SystemExit("no jackd")
print("jackd: %d Hz, %d frames per period" % (c.samplerate, c.blocksize))
assert (c.samplerate, c.blocksize) == (48000, 256)
' || { echo "RESULT jackd 2 0"; cat "$logs/jackd.log"; exit 2; }
export JACK_DEFAULT_SERVER="$server" QT_QPA_PLATFORM=offscreen PYTHONUNBUFFERED=1
tab=$(printf '\t')
printf '%s\n' "$list" | while IFS=$tab read -r name command; do
	[ -n "$name" ] || continue
	t0=$(date +%s)
	sh -c "$command" > "$logs/$name.log" 2>&1 < /dev/null
	rc=$?
	echo "RESULT $name $rc $(( $(date +%s) - t0 ))"
	kill -0 $jackd_pid 2>/dev/null || echo "warning: jackd is gone after $name"
done
RUNNER

step "the suites: $suites"
results=$out/results.txt
: > "$results"
failed=0
# shellcheck disable=SC2086
scp $ssh_opts -P "$port" -q "$tmp/runner.sh" user@127.0.0.1:vmtest-run.sh || die "scp failed"
vm "sh vmtest-run.sh $server $memlock" < "$suites_file" > "$out/runner.log" 2>&1 &
runner=$!
# the results as they come, each suite's log copied after it
seen=0
report() {
	grep '^RESULT ' "$out/runner.log" | tail -n +$((seen + 1)) | while read -r _ s rc t; do
		[ "$s" != jackd ] || continue
		rsync -a -e "ssh $ssh_opts -p $port" "user@127.0.0.1:vmtest-logs/$s.log" "$out/" 2>/dev/null || true
		log=$out/$s.log
		fails=$(grep -c '^FAIL' "$log" 2>/dev/null || true)
		skips=$(grep -c 'SKIP' "$log" 2>/dev/null || true)
		case $rc in
			0) result=PASS ;;
			77) result=SKIP ;;
			*) result="FAIL (exit $rc)" ;;
		esac
		printf '%-18s %-14s %4s s  FAIL lines %s, SKIP lines %s\n' "$s" "$result" "$t" \
			"${fails:-0}" "${skips:-0}" | tee -a "$results"
		case $result in
			FAIL*) grep -E '^FAIL|Error|error:|Traceback' "$log" | head -n 8 | sed 's/^/    /' ;;
			SKIP) grep SKIP "$log" | head -n 2 | sed 's/^/    /' ;;
		esac
	done
	seen=$(grep -c '^RESULT ' "$out/runner.log" || true)
}
while kill -0 $runner 2> /dev/null; do
	report
	sleep 2
done
wait $runner || true
report
grep -E '^(memlock|jackd:|warning)' "$out/runner.log" | sed 's/^/   /' || true
if grep -q '^RESULT jackd ' "$out/runner.log"; then
	cat "$out/runner.log" >&2
	die "no jackd in the VM"
fi
if [ "$(grep -c '^RESULT ' "$out/runner.log")" != "$(wc -l < "$suites_file")" ]; then
	tail -n 20 "$out/runner.log" >&2
	echo "the runner ended early (log: $out/runner.log)"
	failed=1
fi
! grep -q ' FAIL (exit' "$results" || failed=1

# The VM's logs: every suite's, jackd's, and the tests' work files (tests/build)
step "logs -> $out"
rsync -a -e "ssh $ssh_opts -p $port" user@127.0.0.1:vmtest-logs/ "$out/" 2>/dev/null || true
vm 'cd anton-ctrl 2>/dev/null && tar -czf - tests/build 2>/dev/null' > "$out/tests-build.tar.gz" || true
vm 'cat /etc/os-release; uname -a; apk info -v 2>/dev/null | grep -E "^(musl|qt6-qtbase|py3-pyside6|python3|jack|pipewire-jack|gcc|anton-ctrl)-[0-9]"' \
	> "$out/vm-info.txt" 2>/dev/null || true

echo
echo "== $(( $(date +%s) - t_start )) s in all; results in $out/results.txt"
cat "$results"
exit $failed
