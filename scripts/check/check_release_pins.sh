#!/usr/bin/env bash
# A consumer pins pp-node and pp-ledger by their library tags, on main and on release branches alike (pp-ledger
# RL013, amended 2026-12-17; pp-node RELEASE.md § Library tags). A library tag is the library's release: cut on a main
# whose checks passed, semver on the API. On a release branch each pp-node / pp-ledger pin must be a lib-vX.Y.Z tag:
# never a candidate or dev tag (-rc.N, -dev.N), a branch or a commit. A release tag from before RL013 (vX.Y.Z) is not
# checked. main may pin any lib-v* tag, so off a release branch this only says so. The same text is in pp-dude,
# pp-node and pp-ledger-apps; keep the copies equal.
#
#   check_release_pins.sh [branch | --release]   (default: the PR's base, else the pushed branch, else HEAD's;
#                                                 --release: a final release tag cut from main)
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
branch="${1:-${GITHUB_BASE_REF:-${GITHUB_REF_NAME:-$(git rev-parse --abbrev-ref HEAD)}}}"
case "$branch" in
  release/* | --release) ;;
  *) echo "release pins: '$branch' is not a release branch (main may pin any lib-v* tag)"; exit 0 ;;
esac

failed=0
checked=0
while read -r repo kind ref; do
  checked=1
  if [[ "$kind" != "TAG" ]]; then
    echo "FAIL: $repo is pinned by $kind $ref: a release branch pins a library tag (lib-vX.Y.Z)"
    failed=1
    continue
  fi
  if [[ "$ref" =~ ^lib-v[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "release pins: $repo $ref is a library tag"
  elif [[ "$ref" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "release pins: $repo $ref is a release tag from before RL013: not checked"
  else
    echo "FAIL: $repo $ref is not a library tag (a candidate, dev or other tag): a release branch pins lib-vX.Y.Z"
    failed=1
  fi
done < <(grep -oE '^pp_pin\((pp-node|pp-ledger) +[A-Z]+ +[^ )]+' cmake/PpPins.cmake |
  sed -E 's/^pp_pin\(([a-z-]+) +([A-Z]+) +/\1 \2 /')
[[ "$checked" == 1 ]] || echo "release pins: no pp-node or pp-ledger pin"
exit "$failed"
