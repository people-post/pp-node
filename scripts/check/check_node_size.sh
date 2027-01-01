#!/usr/bin/env bash
# The default pp-node stays small (projects/node-relay NR001): its stripped binary, and the layers its Dockerfile COPYs
# into the image, each under a budget. The OS layers (base, apt) are reported but not budgeted. pp-node-plus has no budget. Raising one is a deliberate edit here, in the PR that
# needs it, with the reason in its description.
#
# Usage: check_node_size.sh <stripped pp-node> [<pp-node image>]
#   CI's node-editions job (.github/workflows/build.yml) runs it on scripts/platform/pp_node_package_linux.sh's output.
set -euo pipefail

# Measured 2026-11-27 (linux amd64, Release, ledger on): binary 12,269,032 bytes; image over its base 15,198,666 bytes.
# Measured 2026-12-19 (the same, pp-cpp-mesh v14.6.0 + projects/home-node hn6's parties and operator status): binary
# 14,736,632 bytes, COPYed 14,814,315 bytes. The binary's budget went from 14 to 15 MiB then (hn6: who the node talks to).
# Measured 2026-12-29 (the same, pp-cpp-mesh v16.3.1; CI 15,592,824 bytes) when a Linux Release build began to drop the
# sections nothing refers to (CMakeLists.txt): binary 15,596,920 bytes before, 12,016,536 after; COPYed 12,094,219.
# Both budgets came down to 12 MiB then: half a MiB of room, for the DHT's helping (about 150 KiB) and what follows.
# Measured 2027-01-01 (the same, CI): at 43381f36 binary 12,499,896 bytes, COPYed 12,577,580 (5,332 bytes under);
# the pins of pp-cpp-mesh v16.33.1, amp v10.0.2, core v9.6.0 and common v1.18.0 add 28,672 bytes (binary 12,528,568,
# COPYed 12,606,252). Both budgets went to 12.5 MiB then: half a MiB of room again.
BINARY_BUDGET=$((12 * 1024 * 1024 + 512 * 1024))
IMAGE_COPY_BUDGET=$((12 * 1024 * 1024 + 512 * 1024))

[[ $# -ge 1 && $# -le 2 ]] || { echo "usage: $(basename "$0") <stripped pp-node> [<pp-node image>]" >&2; exit 2; }
bin="$1"
image="${2:-}"
[[ -f "${bin}" ]] || { echo "error: no binary: ${bin}" >&2; exit 2; }

mib() { awk -v b="$1" 'BEGIN { printf "%.1f MiB", b / 1048576 }'; }
fail=0

if file "${bin}" 2>/dev/null | grep -q 'not stripped'; then
  echo "error: ${bin} is not stripped (run the package script's build step)" >&2
  exit 2
fi
size="$(stat -c %s "${bin}")"
echo "pp-node binary: ${size} bytes ($(mib "${size}")), budget $(mib "${BINARY_BUDGET}")"
if (( size > BINARY_BUDGET )); then
  echo "FAIL: the default pp-node binary is over its budget" >&2
  fail=1
fi

if [[ -n "${image}" ]]; then
  total="$(docker image inspect -f '{{.Size}}' "${image}")"
  copied="$(docker history --no-trunc --human=false --format '{{.Size}}\t{{.CreatedBy}}' "${image}" \
    | awk -F'\t' '$2 ~ /COPY/ { s += $1 } END { printf "%d", s }')"
  (( copied > 0 )) || { echo "error: no COPY layer found in ${image} history" >&2; exit 2; }
  echo "pp-node image: ${total} bytes, ${copied} COPYed ($(mib "${copied}")), budget $(mib "${IMAGE_COPY_BUDGET}"); OS layers $(mib $((total - copied))) not budgeted"
  if (( copied > IMAGE_COPY_BUDGET )); then
    echo "FAIL: the default pp-node image COPYs more than its budget" >&2
    fail=1
  fi
fi

exit "${fail}"
