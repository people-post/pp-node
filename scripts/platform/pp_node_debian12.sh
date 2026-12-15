#!/usr/bin/env bash
# Run a command in the Debian 12 release builder (packaging/pp-node/Dockerfile.build; projects/home-node HN001), on
# this machine's architecture. The repository is mounted at its own path and the command runs as the calling user, so
# what it writes (build trees, dist/) belongs to that user.
#
#   scripts/platform/pp_node_debian12.sh <command> [args...]
#   scripts/platform/pp_node_debian12.sh cmake --build build-pp-node-debian12 --target pp-node
#
# Passed in: every PP_* and CCACHE_* variable (by name, so no value is on a command line), and the user's fetch and
# compiler caches. In a git worktree the repository's git folder is mounted too, so the build can name its commit.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
IMAGE="${PP_NODE_BUILDER_IMAGE:-pp-node-builder:debian12}"

[[ $# -gt 0 ]] || { echo "usage: $(basename "$0") <command> [args...]" >&2; exit 2; }
command -v docker >/dev/null 2>&1 || { echo "error: the Debian 12 builder needs docker" >&2; exit 1; }

# Built once per machine and kept; a changed Dockerfile.build rebuilds only what changed.
docker build -q -t "${IMAGE}" -f "${ROOT}/packaging/pp-node/Dockerfile.build" "${ROOT}/packaging/pp-node" >/dev/null

# The command runs where it was called, when that is inside the repository; otherwise at its root.
workdir="${ROOT}"
[[ "${PWD}" == "${ROOT}"/* ]] && workdir="${PWD}"
args=(--rm --user "$(id -u):$(id -g)" -e HOME=/tmp -v "${ROOT}:${ROOT}" -w "${workdir}")
[[ -t 0 && -t 1 ]] && args+=(-it)

while read -r name; do
  args+=(-e "${name}")
done < <(compgen -e | grep -E '^(PP|CCACHE)_' || true)

# A build tree, output or compiler cache outside the repository is mounted at its own path too.
for dir in "${PP_NODE_BUILD_DIR:-}" "${PP_NODE_OUT_DIR:-}" "${CCACHE_DIR:-}"; do
  [[ -n "${dir}" && "${dir}" == /* && "${dir}" != "${ROOT}" && "${dir}" != "${ROOT}"/* ]] || continue
  mkdir -p "${dir}"
  args+=(-v "${dir}:${dir}")
done

# The user's fetch cache (PpFetchPin's mirrors) and, unless CCACHE_DIR names one, compiler cache. Docker makes a mount's
# parent root's, so each is mounted whole.
cache_home="${XDG_CACHE_HOME:-${HOME}/.cache}"
mkdir -p "${cache_home}/pp-fetch"
args+=(-v "${cache_home}/pp-fetch:/tmp/.cache/pp-fetch" -e XDG_CACHE_HOME=/tmp/.cache)
if [[ -z "${CCACHE_DIR:-}" ]]; then
  mkdir -p "${cache_home}/ccache"
  args+=(-v "${cache_home}/ccache:/tmp/ccache" -e CCACHE_DIR=/tmp/ccache)
fi

common="$(git -C "${ROOT}" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)"
if [[ -n "${common}" && "${common}" != "${ROOT}"/* ]]; then
  args+=(-v "${common}:${common}:ro")
fi

exec docker run "${args[@]}" "${IMAGE}" "$@"
