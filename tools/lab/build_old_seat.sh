#!/usr/bin/env bash
# The old seat (projects/node-lab DESIGN § Versions meet): this commit's lab client built at an older pp-cpp-mesh pin,
# a device whose mesh is behind the node's. tools/lab/build_old_seat.sh <mesh tag> <build dir> [cmake args ...]
#
# The other pins stay this commit's (cmake/PpPins.cmake); only the mesh is another: its tag cloned into the build folder
# (PP_CPP_MESH_REPOSITORY, default GitHub's) and built from there (-DPP_CPP_MESH_SOURCE_DIR; a -DPP_CPP_MESH_GIT_TAG on
# a fresh build folder gives way to the pin at the first configure). The client's source builds at every mesh tag the
# lab crosses: what a newer mesh adds it uses only where the headers have it. Prints the binary's path, for run.sh
# --old-seat.
set -euo pipefail
if [ $# -lt 2 ]; then
  echo "usage: $0 <pp-cpp-mesh tag> <build dir> [cmake args ...]" >&2
  exit 2
fi
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(cd "${here}/../.." && pwd)"
tag="$1"
dir="$2"
shift 2
mkdir -p "${dir}"
mesh="$(cd "${dir}" && pwd)/pp-cpp-mesh-${tag}"
if [ ! -d "${mesh}" ]; then
  git clone --quiet --depth 1 --branch "${tag}" \
    "${PP_CPP_MESH_REPOSITORY:-https://github.com/people-post/pp-cpp-mesh.git}" "${mesh}" >&2
fi
cmake -S "${repo}" -B "${dir}" -G Ninja -DCMAKE_BUILD_TYPE=Release -DPP_NODE_BUILD_TESTS=OFF -DPP_NODE_BUILD_LAB=ON \
  -DPP_CPP_MESH_SOURCE_DIR="${mesh}" "$@" >&2
cmake --build "${dir}" --target pp-node-lab-client >&2
echo "$(cd "${dir}" && pwd)/src/app/node/pp-node-lab-client"
