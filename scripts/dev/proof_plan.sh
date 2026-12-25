#!/usr/bin/env bash
# The plan of a proof (proof.yml, pp-specs DG012 2): checks a library tag and a set of lower tags, and turns the set
# into the configure's overrides. Every input is checked before anything else reads it:
#
#   LIBRARY_TAG     lib-vX.Y.Z, a tag of this repository
#   LIBRARY_COMMIT  the 40-hex commit that tag names; the proof builds this commit
#   SET             entries <repo>=<tag>@<commit>, split by spaces, commas or new lines: each a repository the library
#                   tag's cmake/PpPins.cmake pins, at a release tag (vX.Y.Z or lib-vX.Y.Z) and the commit it names.
#                   A repository left out stays at the library tag's own pin; the build reports what it used.
#
# Each tag must name its commit now (git ls-remote), so a tag that names another commit is refused here; the build
# checks the same again on what its configure fetched. Writes cmake_args and expect_pins to $GITHUB_OUTPUT when set.
set -euo pipefail

fail() { echo "::error::$*" >&2; exit 1; }

# The commit a tag names, into $named: the peeled entry of an annotated tag, else the tag itself; empty when there is
# no such tag. Not run in $(…), so a failed read stops the script as one, and is not taken for a missing tag.
tag_commit() {
  local url="$1" tag="$2" out
  out=$(timeout 60 git ls-remote "$url" "refs/tags/$tag" "refs/tags/$tag^{}") || fail "cannot read the tags of $url"
  named=$(awk -v p="refs/tags/$tag^{}" -v t="refs/tags/$tag" \
    '$2 == p { peeled = $1 } $2 == t { plain = $1 } END { print (peeled != "" ? peeled : plain) }' <<< "$out")
}

[[ "${LIBRARY_TAG:-}" =~ ^lib-v[0-9]+\.[0-9]+\.[0-9]+$ ]] || fail "library tag '${LIBRARY_TAG:-}' is not lib-vX.Y.Z"
[[ "${LIBRARY_COMMIT:-}" =~ ^[0-9a-f]{40}$ ]] || fail "library commit '${LIBRARY_COMMIT:-}' is not a full commit id"

origin=$(git remote get-url origin)
tag_commit "$origin" "$LIBRARY_TAG"
[[ -n "$named" ]] || fail "$LIBRARY_TAG is not a tag of this repository"
[[ "$named" == "$LIBRARY_COMMIT" ]] || fail "$LIBRARY_TAG names $named, not $LIBRARY_COMMIT"

timeout 120 git fetch -q --depth=1 origin "+refs/tags/$LIBRARY_TAG:refs/tags/$LIBRARY_TAG"
pins=$(git show "$LIBRARY_TAG:cmake/PpPins.cmake") || fail "$LIBRARY_TAG has no cmake/PpPins.cmake"

args=()
expect=""
seen=" "
for entry in $(tr ',' ' ' <<< "${SET:-}"); do
  [[ "$entry" =~ ^([a-z0-9][a-z0-9-]*)=((lib-)?v[0-9]+\.[0-9]+\.[0-9]+)@([0-9a-f]{40})$ ]] ||
    fail "'$entry' is not <repo>=<vX.Y.Z or lib-vX.Y.Z>@<full commit>"
  repo="${BASH_REMATCH[1]}" tag="${BASH_REMATCH[2]}" commit="${BASH_REMATCH[4]}"
  [[ "$seen" != *" $repo "* ]] || fail "$repo is in the set twice"
  seen+="$repo "
  grep -qE "^pp_pin\($repo +TAG " <<< "$pins" || fail "$LIBRARY_TAG does not pin $repo: a proof sets only its pins"
  ! grep -qE "^pp_pin\($repo +TAG [^)]* REPOSITORY" <<< "$pins" ||
    fail "$LIBRARY_TAG pins $repo from a repository of its own; a proof reads tags at people-post only"
  tag_commit "https://github.com/people-post/$repo.git" "$tag"
  [[ -n "$named" ]] || fail "$tag is not a tag of $repo"
  [[ "$named" == "$commit" ]] || fail "$repo $tag names $named, not $commit"
  prefix=$(tr 'a-z-' 'A-Z_' <<< "$repo")
  args+=("-D${prefix}_GIT_TAG=$tag")
  expect+="$repo $tag $commit"$'\n'
  echo "proof plan: $repo $tag $commit"
done

echo "proof plan: pp-node $LIBRARY_TAG $LIBRARY_COMMIT; every pin not in the set stays at that tag's own"
if [[ -n "${GITHUB_OUTPUT:-}" ]]; then
  {
    echo "cmake_args=${args[*]}"
    echo "expect_pins<<PP_PROOF_EOF"
    printf '%s' "$expect"
    echo "PP_PROOF_EOF"
  } >> "$GITHUB_OUTPUT"
fi
