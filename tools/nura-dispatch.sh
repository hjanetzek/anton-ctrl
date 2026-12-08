#!/bin/sh
# CI: start a package build workflow for this commit (repository_dispatch) in nura-builds
# (Alpine) or arch-builds (Arch Linux, BUILDS_REPO=hjanetzek/arch-builds) and wait for its run,
# failing with it (the pattern of hjanetzek/mdt's port/ci/nura-dispatch.sh):
#   anton-ctrl-testing  (push to testing: the anton-ctrl-testing package from this commit)
#   anton-ctrl-release  (push to main: the anton-ctrl package from this commit; nura-builds
#                        publishes only when packaging/alpine/APKBUILD's pkgver/pkgrel is newer)
#
#   tools/nura-dispatch.sh EVENT WORKFLOW [ARCHES]
#     EVENT     the repository_dispatch event type
#     WORKFLOW  nura-builds' workflow file that handles it (e.g. anton-ctrl-testing.yml)
#     ARCHES    optional: "all" or a space separated list of aarch64 x86_64 armv7; without it
#               the payload has no "arches" (client_payload is then {"ref": SHA})
# A dispatch GitHub accepts but starts no run for is sent once more after 3 minutes.
# Environment: BUILDS_REPO (default hjanetzek/nura-builds), TOKEN (fine-grained PAT on that
# repository: Contents read and write for the
# dispatch, Actions read to find and watch the run), GITHUB_SHA, GITHUB_STEP_SUMMARY (optional),
# NURA_CANCELLED_OK=1: a cancelled run (superseded by a newer dispatch) doesn't fail this job.
set -e
EVENT="$1"
WORKFLOW="$2"
ARCHES="${3:-}"
NB="${BUILDS_REPO:-hjanetzek/nura-builds}"
NAME="${NB#*/}"
SUMMARY="${GITHUB_STEP_SUMMARY:-/dev/null}"
[ -n "$EVENT" ] && [ -n "$WORKFLOW" ] || { echo "usage: $0 EVENT WORKFLOW [ARCHES]"; exit 2; }
if [ -z "$TOKEN" ]; then
	echo "::notice::no dispatch token for $NB: no $NAME $EVENT"
	exit 0
fi
case "$GITHUB_SHA" in
	[0-9a-f][0-9a-f][0-9a-f][0-9a-f]*) ;;
	*) echo "::error::GITHUB_SHA is not a commit sha: '$GITHUB_SHA'"; exit 1 ;;
esac

t0=$(date -u +%Y-%m-%dT%H:%M:%SZ)
resp="$(mktemp)"
payload='{"event_type":"'"$EVENT"'","client_payload":{"ref":"'"$GITHUB_SHA"'"'
[ -z "$ARCHES" ] || payload="$payload"',"arches":"'"$ARCHES"'"'
payload="$payload}}"
export GH_TOKEN="$TOKEN"

dispatch() {
	code=$(curl -sS -o "$resp" -w '%{http_code}' -X POST -H "Authorization: Bearer $TOKEN" \
		-H "Accept: application/vnd.github+json" "https://api.github.com/repos/$NB/dispatches" \
		-d "$payload")
	if [ "$code" != 204 ]; then
		echo "::error::$NAME dispatch $EVENT: HTTP $code (the token needs Contents: read and write on $NB)"
		cat "$resp"
		exit 1
	fi
	echo "dispatched $EVENT for $GITHUB_SHA${ARCHES:+ ($ARCHES)}"
}

# Its run: titled "<event> <sha>" (the builds repository's run-name); polled every 10 s
find_run() {
	for i in $(seq "$1"); do
		sleep 10
		run=$(gh run list -R "$NB" --workflow "$WORKFLOW" --event repository_dispatch --created ">=$t0" \
			--json databaseId,displayTitle \
			--jq '[.[] | select(.displayTitle | contains("'"$GITHUB_SHA"'"))][0].databaseId // empty') || true
		[ -z "$run" ] || return 0
	done
	return 1
}

# GitHub sometimes accepts a dispatch (204) and starts no run: when none shows up within
# 3 minutes, dispatch once more (a duplicate is harmless: a release of a commit already
# published is a no-op there, a newer testing dispatch cancels the older), then wait 6 more
run=
dispatch
if ! find_run 18; then
	echo "::warning::no $NAME $EVENT run for $GITHUB_SHA after 3 minutes: dispatching again"
	dispatch
	find_run 36 || true
fi
[ -n "$run" ] || { echo "::error::no $NAME $EVENT run for $GITHUB_SHA found after two dispatches (the token needs Actions: read)"; exit 1; }
url="https://github.com/$NB/actions/runs/$run"
echo "$NAME $EVENT for $GITHUB_SHA: $url" | tee -a "$SUMMARY"
if gh run watch "$run" -R "$NB" --exit-status --interval 30 > /dev/null; then
	echo "$NAME $EVENT done: $url" | tee -a "$SUMMARY"
	exit 0
fi
conclusion=$(gh run view "$run" -R "$NB" --json conclusion --jq .conclusion 2>/dev/null || true)
if [ "$conclusion" = cancelled ] && [ "${NURA_CANCELLED_OK:-0}" = 1 ]; then
	echo "::notice::$NAME $EVENT was cancelled (superseded by a newer dispatch): $url" | tee -a "$SUMMARY"
	exit 0
fi
echo "::error::$NAME $EVENT ended '$conclusion': $url"
gh run view "$run" -R "$NB" --log-failed | tail -60 || true
exit 1
