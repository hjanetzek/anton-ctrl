#!/usr/bin/env bash
# worktree.sh - a git worktree for a parallel line of work (firmware-mk1/ is a
# subtree since 2026-12-06, so a worktree is just a worktree; the cli/
# submodule, electraone-cli, is initialised from this checkout's clone).
#
#   tools/worktree.sh add NAME [DIR]   branch NAME from master, worktree in DIR
#                                      (default ../REPO-NAME, REPO the main
#                                      checkout's directory name)
#   tools/worktree.sh finish NAME      list what is to merge (git merge NAME)
#   tools/worktree.sh remove NAME      remove the worktree when it is clean and
#                                      merged (the branch is kept)
set -eu
HERE=$(cd "$(dirname "$0")/.." && pwd)
cmd=${1:-}; name=${2:-}
[ -n "$cmd" ] && [ -n "$name" ] || { sed -n '2,11p' "$0"; exit 2; }
MAIN=$(dirname "$(git -C "$HERE" rev-parse --path-format=absolute --git-common-dir)")
dir=${3:-"$(dirname "$MAIN")/$(basename "$MAIN")-$name"}

case $cmd in
add)
	git -C "$HERE" worktree add -b "$name" "$dir" master
	if [ -d "$MAIN/.git/modules/cli" ]; then
		git -C "$dir" -c protocol.file.allow=always -c "submodule.cli.url=$MAIN/.git/modules/cli" \
			submodule update --init cli
	fi
	echo "worktree $dir: branch $name"
	;;
finish)
	echo "commits on $name not on master:"
	git -C "$HERE" log --oneline "master..$name" | cat
	;;
remove)
	# the data symlink some agents make is not work; anything else is
	if [ -n "$(git -C "$dir" status --porcelain --ignore-submodules=none | grep -v '^?? data$')" ]; then
		echo "$dir has uncommitted changes; not removed"; exit 1
	fi
	if ! git -C "$HERE" merge-base --is-ancestor "$name" master; then
		echo "$dir: $name is not merged into master; not removed"; exit 1
	fi
	[ -L "$dir/data" ] && rm "$dir/data"
	git -C "$HERE" worktree remove --force "$dir"
	;;
*)
	sed -n '2,11p' "$0"; exit 2 ;;
esac
