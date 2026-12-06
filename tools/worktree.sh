#!/usr/bin/env bash
# worktree.sh - a git worktree for a parallel line of work, with the firmware
# submodule cloned from the local hub (~/bastel/github/firmware-mk1, set as
# submodule.firmware-mk1.url in .git/config) on its own firmware branch.
#
#   tools/worktree.sh add NAME [DIR]   outer branch NAME from master, worktree in
#                                      DIR (default ../REPO-NAME, REPO the main
#                                      checkout's directory name), firmware
#                                      branch anton-host-NAME from anton-host
#   tools/worktree.sh finish NAME      fetch anton-host-NAME into this checkout's
#                                      submodule and list what is to merge
#   tools/worktree.sh remove NAME      remove the worktree (branches are kept)
#
# Firmware commits made in the worktree go to the hub with
#   git -C firmware-mk1 push origin anton-host-NAME
# (origin is the local hub there; nothing leaves the machine).
set -eu
HERE=$(cd "$(dirname "$0")/.." && pwd)
HUB=$(git -C "$HERE" config --get submodule.firmware-mk1.url)
cmd=${1:-}; name=${2:-}
[ -n "$cmd" ] && [ -n "$name" ] || { sed -n '2,16p' "$0"; exit 2; }
MAIN=$(dirname "$(git -C "$HERE" rev-parse --path-format=absolute --git-common-dir)")
dir=${3:-"$(dirname "$MAIN")/$(basename "$MAIN")-$name"}

case $cmd in
add)
	git -C "$HERE" worktree add -b "$name" "$dir" master
	git -C "$HUB" branch "anton-host-$name" anton-host
	git -C "$dir" -c protocol.file.allow=always submodule update --init \
		--reference "$HERE/.git/modules/firmware-mk1" firmware-mk1
	git -C "$dir" -c protocol.file.allow=always -c "submodule.cli.url=$HERE/.git/modules/cli" \
		submodule update --init cli
	git -C "$dir/firmware-mk1" fetch -q origin
	git -C "$dir/firmware-mk1" checkout -q -b "anton-host-$name" "origin/anton-host-$name"
	git -C "$dir/firmware-mk1" branch -q --set-upstream-to "origin/anton-host-$name"
	echo "worktree $dir: branch $name, firmware branch anton-host-$name"
	;;
finish)
	git -C "$HERE/firmware-mk1" fetch -q hub "anton-host-$name:anton-host-$name" 2>/dev/null \
		|| git -C "$HERE/firmware-mk1" fetch -q "$HUB" "anton-host-$name:anton-host-$name"
	echo "firmware commits on anton-host-$name not on anton-host:"
	git -C "$HERE/firmware-mk1" log --oneline "anton-host..anton-host-$name" | cat
	echo "outer commits on $name not on master:"
	git -C "$HERE" log --oneline "master..$name" | cat
	;;
remove)
	# git refuses worktrees with submodules; refuse uncommitted work ourselves
	if [ -n "$(git -C "$dir" status --porcelain --ignore-submodules=none)" ] \
		|| [ -n "$(git -C "$dir/firmware-mk1" status --porcelain 2>/dev/null)" ]; then
		echo "$dir has uncommitted changes; not removed"; exit 1
	fi
	if [ -n "$(git -C "$dir/firmware-mk1" log --oneline "@{u}..HEAD" 2>/dev/null)" ]; then
		echo "$dir: firmware commits not pushed to the hub; not removed"; exit 1
	fi
	git -C "$HERE" worktree remove --force "$dir"
	;;
*)
	sed -n '2,16p' "$0"; exit 2 ;;
esac
