#!/usr/bin/env bash
# local-pkg.sh - an Arch package of anton-ctrl from a local commit, for testing an
# unreleased master (or a branch) with zynthian in a VM before anything is released
# (scp it in, then `sudo pacman -U ./FILE`; tools/vm-test.sh --pkg ./FILE does the same).
#
#   tools/local-pkg.sh [REV] [--out DIR]
#
# REV: a commit, branch or tag of this checkout (default HEAD; committed work only: the
# tree's uncommitted changes are not in it). DIR: where the package goes (default
# build/pkg). Prints the package's path last.
#
# packaging/arch/PKGBUILD's build() and package(), with the source a git+file clone of
# REV, and pkgver 0.1.0.r<the commit's UTC time>.g<short hash> (newer than a release of an
# older commit, older than a release of a newer one). Built for a generic x86-64 (or
# aarch64) CPU, not the host's own flags (-march=native would not run in every VM): a
# makepkg.conf of its own, with the host's makedepends (cmake ninja make zlib lv2 python,
# qt6-base, qt6-declarative, jack) already installed.
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
rev=HEAD
out="$here/build/pkg"
while [ $# -gt 0 ]; do
	case $1 in
		--out) out=$2; shift ;;
		-h | --help) sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
		-*) echo "local-pkg.sh: unknown option $1" >&2; exit 2 ;;
		*) rev=$1 ;;
	esac
	shift
done

sha=$(git -C "$here" rev-parse --verify "$rev^{commit}")
# the repository itself (a worktree's .git is a file makepkg can't clone from); makepkg
# clones its refs, so REV must be on a branch or tag
repo=$(git -C "$here" rev-parse --path-format=absolute --git-common-dir)
short=$(git -C "$here" rev-parse --short=9 "$sha")
when=$(TZ=UTC git -C "$here" show -s --format=%cd --date=format-local:%Y%m%d%H%M%S "$sha")
version="0.1.0.r$when.g$short"

work=$(mktemp -d "${TMPDIR:-/tmp}/anton-local-pkg.XXXXXX")
trap 'rm -rf "$work"' EXIT

# the PKGBUILD as of REV, its source this checkout at REV
git -C "$here" show "$sha:packaging/arch/PKGBUILD" >"$work/PKGBUILD"
sed -i \
	-e "s|^pkgver=.*|pkgver=$version|" \
	-e "s|^source=.*|source=(\"anton-ctrl::git+file://$repo#commit=$sha\")|" \
	"$work/PKGBUILD"

# makepkg.conf: the system's, then generic flags (no -march=native, no LTO, no debug
# package); in $work, so makepkg.conf.d of the system is not read after it
case $(uname -m) in
	x86_64) march="-march=x86-64 -mtune=generic" ;;
	aarch64) march="-march=armv8-a" ;;
	*) march="" ;;
esac
{
	cat /etc/makepkg.conf
	echo "CFLAGS=\"$march -O2 -pipe -fno-plt -fexceptions -Wp,-D_FORTIFY_SOURCE=3 -fstack-clash-protection\""
	echo 'CXXFLAGS="$CFLAGS -Wp,-D_GLIBCXX_ASSERTIONS"'
	echo 'LDFLAGS="-Wl,-O1 -Wl,--sort-common -Wl,--as-needed -Wl,-z,relro -Wl,-z,now"'
	echo 'LTOFLAGS=""'
	echo 'OPTIONS=(strip docs !libtool !staticlibs emptydirs zipman purge !debug !lto !autodeps)'
	echo 'BUILDENV=(!distcc color !ccache check !sign)'
	echo "PKGDEST=\"$work/out\""
	echo "SRCDEST=\"$work/sources\""
	echo 'PKGEXT=".pkg.tar.zst"'
} >"$work/makepkg.conf"
mkdir -p "$work/out" "$work/sources"

echo "local-pkg.sh: anton-ctrl $version-1 from $sha"
(cd "$work" && makepkg --config "$work/makepkg.conf" -f --noconfirm --nocheck)

mkdir -p "$out"
pkg=$(ls "$work/out"/anton-ctrl-"$version"-*.pkg.tar.zst)
cp "$pkg" "$out/"
echo "$out/$(basename "$pkg")"
