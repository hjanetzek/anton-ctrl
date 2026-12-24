#!/bin/sh
usage_text='vm-test.sh - the test suites in a throwaway QEMU VM of zynthian (x86_64 under KVM), made
with zynthian-ui'"'"'s VM tools. Default: Arch (glibc; arch-builds'"'"' zynthian base, the packages
the Arch images run); --distro nura: Nura (postmarketOS / Alpine edge, musl: the libc and the
packages the devices run, to catch musl and Alpine problems before nura-builds does). Local only
(needs zynthian-ui'"'"'s tools and the distro'"'"'s base VM on this machine); not for GitHub CI.
README "Testing in a VM".

Usage: tools/vm-test.sh [options] [SUITE...]

  --distro D    arch (the default) or nura. nura: Alpine edge'"'"'s libxml2 soname transition
                (2026-12) stops the apk add of the build dependencies until it is through
  --build       build this tree in the VM and run the suites on that build (the default)
  --pkg [FILE]  install anton-ctrl in the VM: the published package (Arch: pacman from the
                arch-builds repository; Nura: apk from nura-builds'"'"'), or FILE, a local package
                (Arch: a .pkg.tar.zst, pacman -U; Nura: a .apk, apk add --allow-untrusted); the
                library suites then run against /usr/lib/libanton.so.1 (and the AntonWidget
                module of the package). With --build as well: both, the build'"'"'s suites first.
                FILE must come with a path (./x) or end in .apk or .pkg.tar.*. --apk: the same
  --pkg-tests REF|tree
                the tests for --pkg: those of REF, or this tree'"'"'s as it is (tree). Default: the
                package'"'"'s own commit, found by the commit time in its version (arch-builds:
                <pkgver>.r<YYYYmmddHHMMSS, UTC>-<pkgrel>; nura-builds: <pkgver>_git<YYYYmmddHHMMSS,
                UTC>-r<N>; git fetch when it is newer than this clone). --apk-tests: the same
  --data        also sync data/ (the community presets; local runs only: they are never
                published, and nothing here commits them anywhere)
  --keep        leave the VM running at the end (for debugging; remove it with
                $ZYNTHIAN_UI_DIR/tools/vm_new.sh rm NAME). Default: removed at the end,
                also on a failure or Ctrl-C
  --memlock-default
                keep the VM'"'"'s memlock limit for the suites (Nura: 8 MB; Arch: unlimited
                already); default unlimited: jackd2'"'"'s libjack says "Cannot lock down ...
                memory area" on stderr below what it needs, which anton_test.py'"'"'s
                quiet-library check counts against the library
  --name NAME   the VM'"'"'s name under $ZYN_VM_BASE (default anton-vmtest-DISTRO-PID)
  -c CPUS       virtual CPUs (default 4)
  --all         every suite (the default set leaves out run, presetfiles and fuzz: CI runs those
                on every push)
  --no-ccache   build without the shared ccache (default: build-vm/ccache-DISTRO on this
                machine, one per distro since the compilers differ, synced into the VM before
                the build and back after it)
  -m MEM        memory (default 4G)
  -o DIR        the logs (default build-vm/NAME in this tree)
  -h            this text

SUITE: run (tests/run.sh), anton, anton-jack, modulation, pattern, timing, mpe, presets, widget, presetfiles,
fuzz, engine, jack, grid (default: the quick set, all but run, presetfiles and fuzz; --all: all
of them); with --pkg (only): pkg-anton, pkg-anton-jack, pkg-modulation, pkg-pattern,
pkg-presets, pkg-grid, pkg-widget-lib (apk-*: the same). The JACK suites run on a private dummy
jackd in the VM (jackd2 in /opt/jack, zynthian-ui'"'"'s test VM setup; jackd --no-realtime -n NAME
-d dummy -r48000 -p256: the values attached, musl'"'"'s getopt misparses separate ones; on Arch
its libjack through /opt/jack/env.sh), JACK_DEFAULT_SERVER set for them.

Environment:
  ZYNTHIAN_UI_DIR   zynthian-ui checkout with tools/vm_new.sh and tools/test_vm.sh
                    (default ~/bastel/github/zynthian-ui); its scripts are only called
  ZYNTHIAN_UI_REF   a ref of that checkout to take the tools from (git archive into a
                    temporary directory) instead of its working tree
  ZYN_VM_BASE       the VM directory (zynthian-ui'"'"'s; default /mnt/ssd860/qemu)
  ARCH_BUILDS_DIR   the arch-builds checkout whose tools/vm.sh makes the Arch VMs (zynthian-ui'"'"'s
                    default ~/bastel/github/arch-builds)

Exit status: 0 when every suite passed or skipped, 1 when one failed, 2 on a setup error.'
set -eu

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
usage() { printf '%s\n' "$usage_text"; exit "${1:-0}"; }
die() { echo "vm-test.sh: $*" >&2; exit 2; }

distro=arch do_build=0 do_pkg=0 pkg_file='' pkg_tests='' sync_data=0 keep=0 name='' cpus=4 mem=4G
out='' memlock=1 all=0 ccache=1
while [ $# -gt 0 ]; do
	case $1 in
		--distro) [ $# -ge 2 ] || usage 1; distro=$2; shift ;;
		--distro=*) distro=${1#--distro=} ;;
		--build) do_build=1 ;;
		--pkg | --apk)
			do_pkg=1
			case ${2:-} in */* | *.apk | *.pkg.tar.*) pkg_file=$2; shift ;; esac
			;;
		--pkg-tests | --apk-tests) pkg_tests=$2; shift ;;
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
case $distro in
	arch | nura) ;;
	*) die "unknown distro '$distro' (arch or nura)" ;;
esac
[ $do_pkg = 1 ] || do_build=1
if [ -n "$pkg_file" ]; then
	[ -f "$pkg_file" ] || die "no $pkg_file"
	pkg_file=$(cd "$(dirname "$pkg_file")" && pwd)/$(basename "$pkg_file")
	case $distro:$pkg_file in
		arch:*.apk) die "$pkg_file: an Alpine package (--distro nura)" ;;
		nura:*.pkg.tar.*) die "$pkg_file: an Arch package (the default distro, not --distro nura)" ;;
	esac
fi

build_suites="run anton anton-jack modulation pattern timing mpe presets widget presetfiles fuzz engine jack grid"
# the quick set: what needs a real system (JACK, PySide6, the distro's libc and Qt at run time);
# the sims, the preset files and the fuzz replay run in CI's containers on every push
quick_suites="anton anton-jack modulation pattern timing mpe presets widget engine jack grid"
pkg_suites="anton anton-jack modulation pattern presets grid widget-lib"
pkg_names=$(echo "$pkg_suites" | sed 's/[a-z][a-z-]*/pkg-&/g')
# (apk-SUITE, the older name: pkg-SUITE)
suites=$(for s in "$@"; do echo "$s"; done | sed 's/^apk-/pkg-/' | tr '\n' ' ' | sed 's/ $//')
if [ -z "$suites" ]; then
	if [ $do_build = 1 ]; then
		if [ $all = 1 ]; then suites=$build_suites; else suites=$quick_suites; fi
	fi
	[ $do_pkg = 0 ] || suites="${suites:+$suites }$pkg_names"
elif [ $do_pkg = 1 ]; then
	# named suites with --pkg: the library ones against the package as well
	more=
	for s in $suites; do
		case " $pkg_suites " in *" $s "*) more="$more pkg-$s" ;; esac
	done
	[ $do_build = 1 ] || suites=
	suites="${suites:+$suites }${more# }"
fi
for s in $suites; do
	case " $build_suites $pkg_names " in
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
if [ $distro = arch ]; then
	# arch-builds' zynthian base (its tools/vm.sh makes the overlay, in the same VM directory)
	base=$ZYN_VM_BASE/arch-zynthian/arch-zynthian-current
	[ -e "$base" ] || die "no Arch base VM ($base: arch-builds' tools/vm.sh; zynthian-ui's docs/qemu-testing.md \"Arch VMs\")"
else
	base=$ZYN_VM_BASE/base/base-current
	[ -e "$base" ] || die "no Nura base VM ($base: zynthian-ui's tools/vm_base.sh create)"
fi

name=${name:-anton-vmtest-$distro-$$}
vmdir=$ZYN_VM_BASE/$name
[ ! -e "$vmdir" ] || die "$vmdir exists (another --name, or $ztools/vm_new.sh rm $name)"
out=${out:-$repo/build-vm/$name}
mkdir -p "$out"
out=$(cd "$out" && pwd)
t_start=$(date +%s)

step() { echo "== $* ($(( $(date +%s) - t_start )) s)"; }

step "the $distro VM $name ($cpus vCPUs, $mem; overlay of $(basename "$(readlink -f "$base")"))"
created=1
"$ztools/vm_new.sh" --distro "$distro" -c "$cpus" -m "$mem" -A none "$name" > "$out/vm_new.log" 2>&1 ||
	{ cat "$out/vm_new.log" >&2; die "vm_new.sh failed"; }
# its SSH port: picked at the creation (vm.env), never a fixed one
port=$(sed -n 's/^SSH_PORT=//p' "$vmdir/vm.env" 2>/dev/null) || port=
[ -n "$port" ] || port=$("$ztools/vm_new.sh" port "$name") || die "no SSH port for $name"
ssh_opts="-o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=10 -o ServerAliveInterval=30"
# shellcheck disable=SC2086
vm() { ssh $ssh_opts -p "$port" user@127.0.0.1 "$@"; }

# zynthian-ui's test VM setup (test_vm.sh setup on this overlay): the kiosk session off and a
# private jackd: jack2 (Arch) or Alpine's jack (Nura) unpacked to /opt/jack, since it conflicts
# with pipewire-jack, and the /usr/local/bin/jackd wrapper; a dummy jackd checked.
# Nura: jack's libjack first in musl's library path, the wrapper attaches separate driver option
# values (musl's getopt). Arch: the test dependencies are in the base already (vm.sh setup-deps
# checks them again); jack2's libjack only through /opt/jack/env.sh (LD_LIBRARY_PATH), which
# the runner sources
step "test_vm.sh setup (the kiosk off, jackd in /opt/jack)"
"$ztools/test_vm.sh" --distro "$distro" -d "$vmdir" setup > "$out/setup.log" 2>&1 ||
	{ tail -n 20 "$out/setup.log" >&2; die "test_vm.sh setup failed (log: $out/setup.log)"; }

# The build dependencies: the package recipe's (Arch: packaging/arch/PKGBUILD's depends and
# makedepends; Nura: packaging/alpine/APKBUILD's makedepends), and what the tests and the window
# need besides (Python, PySide6 for widget_test, Qt SVG and Quick for --hires and the window,
# bc, rsync, git, ccache; Nura: bash, linux-headers)
if [ $distro = arch ]; then
	recipe=$(bash --noprofile --norc -c '. "$1"; echo "${depends[*]} ${makedepends[*]}"' - \
		"$repo/packaging/arch/PKGBUILD") || recipe=
	[ -n "$recipe" ] || die "no depends/makedepends in packaging/arch/PKGBUILD"
	packages="python pyside6 bc rsync"
	[ $do_build = 0 ] || packages="$packages $recipe qt6-svg qt6-declarative git"
	[ $do_build = 0 ] || [ $ccache = 0 ] || packages="$packages ccache"
	packages=$(echo "$packages" | tr ' ' '\n' | awk 'NF && !seen[$0]++' | tr '\n' ' ' | sed 's/ $//')
	# (the missing ones: pacman -T; a virtual one, jack, is there as pipewire-jack)
	step "pacman -S $packages (the missing ones)"
	vm "set -e; sudo pacman -Sy --noconfirm >/dev/null
		missing=\$(pacman -T $packages || true)
		echo missing: \$missing
		[ -z \"\$missing\" ] || sudo pacman -S --noconfirm --needed \$missing" > "$out/packages.log" 2>&1 ||
		{ tail -n 20 "$out/packages.log" >&2; die "pacman -S failed (log: $out/packages.log)"; }
	grep '^missing:' "$out/packages.log" | sed 's/^/   /' || true
else
	makedepends=$(sed -n 's/^makedepends="\(.*\)"/\1/p' "$repo/packaging/alpine/APKBUILD")
	[ -n "$makedepends" ] || die "no makedepends in packaging/alpine/APKBUILD"
	packages="python3 bash bc rsync"
	[ $do_build = 0 ] || packages="$packages $makedepends qt6-qtsvg-dev linux-headers git"
	[ $do_build = 0 ] || [ $ccache = 0 ] || packages="$packages ccache"
	step "apk add $packages"
	if ! vm "sudo apk add -q $packages" > "$out/packages.log" 2>&1; then
		tail -n 20 "$out/packages.log" >&2
		if grep -q libxml2 "$out/packages.log"; then
			die "apk add failed on libxml2: expected until Alpine edge's libxml2 soname transition (2026-12) is through for Nura's packages; the default distro (Arch) runs the suites meanwhile (log: $out/packages.log)"
		fi
		die "apk add failed (log: $out/packages.log; Alpine edge's libxml2 transition, 2026-12, may be the cause until it is through)"
	fi
fi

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
	# Qt 6 (the window, --hires and the AntonWidget module) when Qt Quick's CMake files are
	# there, else HIRES=OFF as the package.
	# A ccache shared by the VMs of a distro: build-vm/ccache-DISTRO here (the compilers differ),
	# synced in before the build and back after it (the tree's path in the VM is always
	# ~/anton-ctrl, so the entries match)
	launcher=
	cache=$repo/build-vm/ccache-$distro
	if [ $ccache = 1 ]; then
		# (build-vm/ccache, from before there were two, was Nura's)
		[ $distro != nura ] || [ -e "$cache" ] || [ ! -d "$repo/build-vm/ccache" ] ||
			mv "$repo/build-vm/ccache" "$cache"
		mkdir -p "$cache"
		rsync -a -e "ssh $ssh_opts -p $port" "$cache/" user@127.0.0.1:ccache/
		launcher='-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache'
	fi
	step "build (cmake, ninja$([ $ccache = 0 ] || echo ", ccache-$distro"))"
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
		rsync -a --delete -e "ssh $ssh_opts -p $port" user@127.0.0.1:ccache/ "$cache/"
		grep -iE 'hits|misses' "$out/build.log" | head -n 3 || true
	fi
	grep -E '^HIRES=|warning:' "$out/build.log" | sort | uniq -c | sort -rn | head -n 10 || true
fi

if [ $do_pkg = 1 ]; then
	if [ -n "$pkg_file" ]; then
		f=$(basename "$pkg_file")
		if [ $distro = arch ]; then
			install="pacman -U --noconfirm /tmp/$f"
		else
			install="apk add -q --allow-untrusted /tmp/$f"
		fi
		step "$install (a local package)"
		# shellcheck disable=SC2086
		scp $ssh_opts -P "$port" -q "$pkg_file" user@127.0.0.1:/tmp/ || die "scp failed"
		vm "sudo $install" >> "$out/packages.log" 2>&1 ||
			{ tail -n 20 "$out/packages.log" >&2; die "$install failed"; }
	elif [ $distro = arch ]; then
		step "pacman -S anton-ctrl (arch-builds)"
		vm 'sudo pacman -S --noconfirm anton-ctrl' >> "$out/packages.log" 2>&1 ||
			{ tail -n 20 "$out/packages.log" >&2; die "pacman -S anton-ctrl failed"; }
	else
		step "apk add anton-ctrl (nura-builds)"
		vm 'sudo apk add -q anton-ctrl' >> "$out/packages.log" 2>&1 ||
			{ tail -n 20 "$out/packages.log" >&2; die "apk add anton-ctrl failed"; }
	fi
	# Its version: Arch <pkgver>.r<time>-<pkgrel> (pacman -Q), Nura <pkgver>_git<time>-r<N>
	if [ $distro = arch ]; then
		pkgver=$(vm 'pacman -Q anton-ctrl' | sed -n 's/^anton-ctrl \(.*\)$/\1/p')
	else
		pkgver=$(vm 'apk info -v 2>/dev/null' | sed -n 's/^anton-ctrl-\([0-9].*\)$/\1/p' | head -n 1)
	fi
	[ -n "$pkgver" ] || die "no anton-ctrl installed in the VM (log: $out/packages.log)"
	{ echo "anton-ctrl $pkgver"; vm 'ls -l /usr/lib/libanton.so*'; } | tee "$out/pkg-installed.txt"
	# The tests of the package's own commit (they match its API: the tree's may need newer
	# symbols): both builders put the commit's time (UTC) into the version (arch-builds'
	# .r<time>, nura-builds' _git<time>), found among this repository's commits (git fetch when
	# the package is newer than them), or --pkg-tests
	if [ -z "$pkg_tests" ]; then
		stamp=$(echo "$pkgver" | grep -oE '(\.r|_git)[0-9]{14}' | grep -oE '[0-9]{14}' | head -n 1) || stamp=
		[ -n "$stamp" ] || die "anton-ctrl $pkgver: no .r<time> or _git<time> in its version (--pkg-tests REF)"
		pkg_tests=$(TZ=UTC git -C "$repo" log --all --date=format-local:%Y%m%d%H%M%S \
			--format='%H %cd' | awk -v s="$stamp" '$2 == s { print $1; exit }')
		[ -n "$pkg_tests" ] ||
			die "anton-ctrl $pkgver: no commit of $stamp (UTC) here (git fetch; or --pkg-tests REF|tree)"
	fi
	if [ "$pkg_tests" = tree ]; then
		step "sync the tests of $repo -> VM:~/anton-pkg (anton-ctrl $pkgver)"
		rsync -a --delete -e "ssh $ssh_opts -p $port" --exclude=/.git --exclude='/build/' \
			--exclude='/build-*/' --exclude=/tests/build/ --exclude=__pycache__ --exclude=/data \
			--exclude=/firmware-mk1 "$repo/" user@127.0.0.1:anton-pkg/
	else
		step "the tests of $(git -C "$repo" log -1 --format='%h (%ci)' "$pkg_tests") -> VM:~/anton-pkg (anton-ctrl $pkgver)"
		# shellcheck disable=SC2046 # the paths that commit has
		git -C "$repo" archive "$pkg_tests" $(git -C "$repo" ls-tree --name-only "$pkg_tests" |
			grep -x -E 'tests|zynlibs|tools|presets') |
			vm 'rm -rf anton-pkg && mkdir anton-pkg && tar -x -C anton-pkg' || die "git archive $pkg_tests failed"
	fi
	[ $sync_data = 0 ] || [ ! -e "$repo/data" ] ||
		rsync -a --delete -e "ssh $ssh_opts -p $port" "$repo/data/" user@127.0.0.1:anton-pkg/data/
fi

# SUITE -> the command in ~/anton-ctrl (pkg-*: in ~/anton-pkg) (exit 77 or only SKIP: skipped)
lib=/usr/lib/libanton.so.1
pkg_command() {
	echo "cd ~/anton-pkg && { test -x $1 || { echo 'SKIP: no $1 at the package'\''s commit'; exit 77; }; } && ANTON_LIB=$lib $*"
}
command_of() {
	case $1 in
		run) echo 'tests/run.sh' ;;
		anton) echo 'tests/anton_test.py' ;;
		anton-jack) echo 'tests/anton_test.py --jack' ;;
		modulation) echo 'tests/modulation_test.py --jack' ;;
		pattern) echo 'tests/pattern_test.py --jack' ;;
		timing) echo 'build/timing_rt_test --fixture tests/fixtures/timing/timing.epr; a=$?; tests/timing_test.py --jack --compare; b=$?; [ $a = 0 ] && [ $b = 0 ]' ;;
		mpe) echo 'build/pernote_rt_test --fixture tests/fixtures/pernote/pernote.epr; a=$?; tests/mpe_jack_test.py --jack; b=$?; [ $a = 0 ] && [ $b = 0 ]' ;;
		presets) echo 'tests/presets_test.py --jack' ;;
		widget) echo 'python3 -c "import PySide6.QtQuick" && test -d build/qml/AntonWidget || { echo "SKIP: no PySide6 or no build/qml/AntonWidget (Qt 6.12 Quick)"; exit 77; }; tests/widget_test.py' ;;
		presetfiles) echo 'tests/presetfiles_test.sh' ;;
		fuzz) echo 'tests/fuzz_replay.sh' ;;
		engine) echo 'tests/engine_test.py' ;;
		jack) echo 'tests/jack_test.py' ;;
		grid) echo 'tests/grid_fixtures_test.py' ;;
		# (the package's suites in ~/anton-pkg, with the tests of its commit; a test that commit
		# doesn't have yet is skipped)
		pkg-anton) pkg_command tests/anton_test.py --lib $lib ;;
		pkg-anton-jack) pkg_command tests/anton_test.py --lib $lib --jack ;;
		pkg-modulation) pkg_command tests/modulation_test.py --lib $lib --jack ;;
		pkg-pattern) pkg_command tests/pattern_test.py --lib $lib --jack ;;
		pkg-presets) pkg_command tests/presets_test.py --lib $lib --jack ;;
		pkg-grid) pkg_command tests/grid_fixtures_test.py --lib $lib ;;
		# the package's AntonWidget module in PySide6 (widget_test.py's module check; its frames
		# need build/anton --hires, which the package doesn't ship)
		pkg-widget-lib) echo 'cd ~/anton-pkg && test -d /usr/lib/zynthian/qml/AntonWidget || { echo "SKIP: no /usr/lib/zynthian/qml/AntonWidget in the package"; exit 77; }; tests/widget_test.py --plugin-only --qml /usr/lib/zynthian/qml' ;;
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
# Arch: jack2's libjack for the private jackd's clients (else pipewire-jack's: PipeWire);
# Nura has it first in musl's library path
[ ! -f /opt/jack/env.sh ] || . /opt/jack/env.sh
# a private dummy jackd: the wrapper (/usr/local/bin/jackd, zynthian-ui's test VM setup) sets
# JACK_DRIVER_DIR; the driver's values attached (-r48000 -p256): musl's getopt misparses
# separate ones (glibc's doesn't, the same works on both)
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
if [ $distro = arch ]; then
	info='pacman -Q glibc qt6-base pyside6 python pipewire-jack gcc anton-ctrl 2>/dev/null; cat /opt/jack/.pkg'
else
	info='apk info -v 2>/dev/null | grep -E "^(musl|qt6-qtbase|py3-pyside6|python3|jack|pipewire-jack|gcc|anton-ctrl)-[0-9]"'
fi
vm "cat /etc/os-release; uname -a; $info" > "$out/vm-info.txt" 2>/dev/null || true

echo
echo "== $(( $(date +%s) - t_start )) s in all; results in $out/results.txt"
cat "$results"
exit $failed
