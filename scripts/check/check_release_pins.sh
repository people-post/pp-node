#!/usr/bin/env bash
# A release branch ships only library code a product release tested (pp-ledger RL013; pp-node RELEASE.md § Library
# tags): each pp-node / pp-ledger pin there is a lib-vX.Y.Z tag whose commit a released vX.Y.Z of that repo contains.
# main may pin any lib-v* tag, so off a release branch this only says so. A release tag from before RL013 (vX.Y.Z,
# release/vX.Y.Z) is not checked; a candidate or dev tag (-rc.N, -dev.N) fails, as RL005 already said.
#
#   scripts/check/check_release_pins.sh [branch]   (default: the PR's base, else the pushed branch, else HEAD's)
set -euo pipefail
cd "$(git rev-parse --show-toplevel)"
branch="${1:-${GITHUB_BASE_REF:-${GITHUB_REF_NAME:-$(git rev-parse --abbrev-ref HEAD)}}}"
case "$branch" in
  release/*) ;;
  *) echo "release pins: '$branch' is not a release branch (main may pin any lib-v* tag)"; exit 0 ;;
esac

failed=0
while read -r repo tag; do
  case "$tag" in
    lib-v*) ;;
    *-rc.* | *-dev.*)
      echo "FAIL: $repo $tag is a candidate or dev tag: a release branch pins a library tag a release contains"
      failed=1
      continue
      ;;
    *) echo "release pins: $repo $tag is a release tag from before RL013: not checked"; continue ;;
  esac
  tmp="$(mktemp -d)"
  git -C "$tmp" init -q
  git -C "$tmp" fetch -q --filter=blob:none "https://github.com/people-post/$repo.git" '+refs/tags/*:refs/tags/*'
  found=""
  for release in $(git -C "$tmp" tag -l 'v[0-9]*' --sort=version:refname | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$'); do
    if git -C "$tmp" merge-base --is-ancestor "$tag^{commit}" "$release^{commit}" 2>/dev/null; then
      found="$release"
      break
    fi
  done
  rm -rf "$tmp"
  if [[ -n "$found" ]]; then
    echo "release pins: $repo $tag is in the release $found"
  else
    echo "FAIL: $repo $tag is in no released vX.Y.Z of $repo: a release branch ships only tested library code"
    failed=1
  fi
done < <(grep -oE '^pp_pin\((pp-node|pp-ledger) +TAG [^ )]+' cmake/PpPins.cmake | sed -E 's/^pp_pin\(([a-z-]+) +TAG /\1 /')
exit "$failed"
