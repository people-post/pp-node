#!/usr/bin/env bash
# The CMake modules a root loads before pp-cpp-core is fetched are copies of pp-cpp-core's (cpp-source-layout CS012):
# PpFetchPin fetches pp-cpp-core, CompilerCache runs before project(), HostCores runs on its own (cmake -P). Each must be
# byte for byte pp-cpp-core's file at the pinned tag (cmake/PpPins.cmake); fix a copy in pp-cpp-core first.
#
#   ./scripts/check/check_core_cmake_copies.sh                     # against the pinned tag (fetched)
#   PP_CPP_CORE_DIR=../pp-cpp-core ./scripts/check/check_core_cmake_copies.sh   # against a checkout's working tree
set -euo pipefail
cd "$(dirname "$0")/../.."
modules=(PpFetchPin CompilerCache HostCores)

tmp=""
if [ -n "${PP_CPP_CORE_DIR:-}" ]; then
  core_file() { cat "${PP_CPP_CORE_DIR}/cmake/$1.cmake"; }
  where="${PP_CPP_CORE_DIR}"
else
  tag=$(sed -nE 's/^pp_pin\(pp-cpp-core +TAG +([^ )]+).*/\1/p' cmake/PpPins.cmake)
  if [ -z "$tag" ]; then
    echo "FAIL: no pp-cpp-core pin in cmake/PpPins.cmake" >&2
    exit 1
  fi
  tmp=$(mktemp -d)
  trap 'rm -rf "$tmp"' EXIT
  git -C "$tmp" init -q
  git -C "$tmp" -c core.autocrlf=false fetch -q --depth 1 https://github.com/people-post/pp-cpp-core.git "refs/tags/${tag}"
  core_file() { git -C "$tmp" show "FETCH_HEAD:cmake/$1.cmake"; }
  where="pp-cpp-core ${tag}"
fi

failed=0
for m in "${modules[@]}"; do
  if ! diff -u <(core_file "$m") "cmake/$m.cmake" > /dev/null; then
    echo "FAIL: cmake/$m.cmake differs from ${where}'s:"
    diff -u <(core_file "$m") "cmake/$m.cmake" | head -40 || true
    failed=1
  fi
done
[ "$failed" -eq 0 ] && echo "core cmake copies: ok (${where})"
exit "$failed"
