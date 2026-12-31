#!/usr/bin/env bash
# Run the node lab: tools/lab/run.sh <bin dir> [--old-node <dir>] [--old-client <pp-node-lab-client>]
# [--old-seat <pp-node-lab-client>] [--repeat N] [scenario ...] (all when none named). --old-seat: this commit's client
# built at an older pp-cpp-mesh pin (tools/lab/build_old_seat.sh). <bin dir> holds pp-node, pp-node-plus and pp-node-lab-client (a build's
# build/src/app/node, configured with -DPP_NODE_BUILD_LAB=ON). Its machinery is pp-cpp-amp's (tools/lab there: the
# container, netlab.py, labnode.py): LAB_LIB, by default the copy a build fetched at pp-node's pin (BUILD_DIR, default
# build/: _deps/pp_cpp_amp-src/tools/lab). Needs Docker. Logs, the nodes' data folders and summary.json: LAB_OUT
# (./lab-out).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "${here}/../.." && pwd)"
lib="${LAB_LIB:-${BUILD_DIR:-${repo}/build}/_deps/pp_cpp_amp-src/tools/lab}"
if [ ! -f "${lib}/netlab.py" ]; then
  echo "no netlab.py in ${lib}: configure the build first, or set LAB_LIB to pp-cpp-amp's tools/lab" >&2
  exit 2
fi
lib="$(realpath "${lib}")"
bin="$(realpath "$1")"
shift
for each in pp-node pp-node-plus pp-node-lab-client; do
  if [ ! -x "${bin}/${each}" ]; then
    echo "no ${each} in ${bin}: build it (pp-node-lab-client needs -DPP_NODE_BUILD_LAB=ON)" >&2
    exit 2
  fi
done
mounts=(-v "${bin}:/lab/bin:ro")
args=(--bin /lab/bin)
while [ $# -gt 0 ]; do
  case "$1" in
    --old-node)
      mounts+=(-v "$(realpath "$2"):/lab/old-node:ro")
      args+=(--old-node /lab/old-node)
      shift 2
      ;;
    --old-client)
      mounts+=(-v "$(realpath "$2"):/lab/old-client:ro")
      args+=(--old-client /lab/old-client)
      shift 2
      ;;
    --old-seat)
      mounts+=(-v "$(realpath "$2"):/lab/old-seat:ro")
      args+=(--old-seat /lab/old-seat)
      shift 2
      ;;
    *)
      break
      ;;
  esac
done
# One lab on a machine at a time: a lab's network namespaces going down make the machine's interface listing wait, which
# would show in another lab's timings. Every lab runner takes this lock (LAB_LOCK to name another file; pp-cpp-amp's
# and pp-cpp-mesh's take the same) and holds it until its container is gone (docker run below inherits it).
lock="${LAB_LOCK:-/tmp/pp-lab.lock}"
exec 9>>"${lock}"
if ! flock -n 9; then
  echo "lab: waiting for the lab running now: $(cat "${lock}.who" 2>/dev/null || echo "(it did not say)")" >&2
  flock 9
fi
echo "pid $$, node ${bin}, from ${PWD}, since $(date -u +%Y-%m-%dT%H:%M:%SZ)" >"${lock}.who"
base="${LAB_BASE_IMAGE:-$(. /etc/os-release && echo "${ID}:${VERSION_ID}")}"
docker build -q -t pp-lab --build-arg "BASE=${base}" "${lib}" >/dev/null
out="${LAB_OUT:-${PWD}/lab-out}"
mkdir -p "${out}"
exec docker run --rm --privileged -e PYTHONPATH=/lab/lib:/lab/tools "${mounts[@]}" \
  -v "${lib}:/lab/lib:ro" -v "${here}:/lab/tools:ro" -v "${repo}/packaging/pp-node/presets:/lab/presets:ro" \
  -v "${out}:/lab/out" \
  pp-lab "${args[@]}" --out /lab/out "$@"
