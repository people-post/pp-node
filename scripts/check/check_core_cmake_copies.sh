#!/usr/bin/env bash
# The CMake modules a root loads before its libraries are fetched are copies (cpp-source-layout CS012, as amended by
# CS016): PpFetchPin fetches them, CompilerCache runs before project(), HostCores runs on its own (cmake -P). Each must
# be byte for byte its home's file at the tag cmake/PpPins.cmake pins: PpFetchPin is pp-cpp-common's, CompilerCache and
# HostCores are pp-cpp-core's. Fix a copy in its home first.
#
#   ./scripts/check/check_core_cmake_copies.sh             # against the pinned tags (fetched)
#   PP_CPP_COMMON_DIR=../pp-cpp-common PP_CPP_CORE_DIR=../pp-cpp-core ./scripts/check/check_core_cmake_copies.sh
#                                                          # against checkouts' working trees (either or both)
set -euo pipefail
cd "$(dirname "$0")/../.."

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

failed=0
# check <repo> <local checkout, or empty> <module>...
check() {
  local repo=$1 dir=$2
  shift 2
  local where tag fetched="$tmp/$repo"
  if [ -n "$dir" ]; then
    where="$dir"
  else
    tag=$(sed -nE "s/^pp_pin\(${repo} +TAG +([^ )]+).*/\1/p" cmake/PpPins.cmake)
    if [ -z "$tag" ]; then
      echo "FAIL: no ${repo} pin in cmake/PpPins.cmake" >&2
      failed=1
      return
    fi
    git -C "$tmp" init -q "$repo"
    git -C "$fetched" -c core.autocrlf=false fetch -q --depth 1 "https://github.com/people-post/${repo}.git" \
      "refs/tags/${tag}"
    where="${repo} ${tag}"
  fi
  local m home
  for m in "$@"; do
    if [ -n "$dir" ]; then
      home="${dir}/cmake/${m}.cmake"
    else
      home="$tmp/${repo}-${m}.cmake"
      git -C "$fetched" show "FETCH_HEAD:cmake/${m}.cmake" > "$home"
    fi
    if ! diff -u "$home" "cmake/${m}.cmake" > /dev/null; then
      echo "FAIL: cmake/${m}.cmake differs from ${where}'s:"
      diff -u "$home" "cmake/${m}.cmake" | head -40 || true
      failed=1
    else
      echo "cmake/${m}.cmake: ok (${where})"
    fi
  done
}

check pp-cpp-common "${PP_CPP_COMMON_DIR:-}" PpFetchPin
check pp-cpp-core "${PP_CPP_CORE_DIR:-}" CompilerCache HostCores
exit "$failed"
