#!/usr/bin/env bash
# Build a stripped Linux pp-node binary, tarball, Debian package and Docker build context — or pp-node-plus's
# (PP_NODE_BINARY=pp-node-plus: pp-node with the add-on services, projects/node-relay NR001; same tree, same version).
# Either binary can be built with another set of services (PP_NODE_SERVICES, PP_NODE_PLUS_SERVICES).
# Releases are built on Debian 12 (projects/home-node HN001): PP_NODE_BUILDER=debian12 runs this script in the Debian 12
# builder (scripts/platform/pp_node_debian12.sh). See docs/RELEASE.md.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
case "${PP_NODE_BUILDER:-host}" in
  host) ;;
  debian12)
    if [[ "${PP_NODE_IN_BUILDER:-}" != debian12 ]]; then
      export PP_NODE_IN_BUILDER=debian12
      # Its own build tree: a tree configured by another compiler is not reused.
      export PP_NODE_BUILD_DIR="${PP_NODE_BUILD_DIR:-${ROOT}/build-pp-node-debian12}"
      exec "${ROOT}/scripts/platform/pp_node_debian12.sh" "${ROOT}/scripts/platform/pp_node_package_linux.sh" "$@"
    fi
    ;;
  *) echo "error: PP_NODE_BUILDER must be host or debian12" >&2; exit 2 ;;
esac
case "${PP_NODE_BINARY:-pp-node}" in
  pp-node) NAME=pp-node ;;
  pp-node-plus) NAME=pp-node-plus ;;
  *) echo "error: PP_NODE_BINARY must be pp-node or pp-node-plus" >&2; exit 2 ;;
esac
BUILD_DIR="${PP_NODE_BUILD_DIR:-${ROOT}/build-pp-node}"
OUT_DIR="${PP_NODE_OUT_DIR:-${ROOT}/dist/${NAME}}"
# Defaults come from CMakeLists.txt (the one place versions are set); CMake's
# project() needs a numeric PP_NODE_VERSION, so there is no "dev" fallback.
cmake_default() {
  sed -n "s/^set($1 \"\([^\"]*\)\".*/\1/p" "${ROOT}/CMakeLists.txt" | head -1
}
# The old names (PP_VERSION, PP_RELEASE_VERSION) are read in 10.2 only (pp-specs cpp-source-layout CS018).
for old in PP_VERSION PP_RELEASE_VERSION; do
  if [ -n "${!old:-}" ]; then
    echo "warning: ${old} is now PP_NODE_${old#PP_}; the old name is read in 10.2 only" >&2
  fi
done
PP_NODE_VERSION="${PP_NODE_VERSION:-${PP_VERSION:-}}"
PP_NODE_RELEASE_VERSION="${PP_NODE_RELEASE_VERSION:-${PP_RELEASE_VERSION:-}}"
RELEASE_VERSION="${PP_NODE_RELEASE_VERSION:-${PP_NODE_VERSION:-$(cmake_default PP_NODE_RELEASE_VERSION)}}"
# CMakeLists.txt's release version is empty when it is the numeric one.
RELEASE_VERSION="${RELEASE_VERSION:-$(cmake_default PP_NODE_VERSION)}"
PROJECT_VERSION="${PP_NODE_VERSION:-${RELEASE_VERSION%%-*}}"
JOBS="${PP_NODE_JOBS:-$(nproc 2>/dev/null || echo 2)}"
# Debian 12's, the oldest system a release runs on (projects/home-node HN001): its image and package promise it.
BASELINE_GLIBC=2.36
BASELINE_GLIBCXX=3.4.30

usage() {
  cat <<EOF
Usage: $(basename "$0") [configure|build|package|all]

  configure  CMake configure (headless, Release, warnings not errors)
  build      Build and strip pp-node (or pp-node-plus)
  package    Write the tarball, the Debian package and the Docker staging dir under dist/<name>/; the binary must run
             on Debian 12 (glibc ${BASELINE_GLIBC}, GLIBCXX_${BASELINE_GLIBCXX})
  all        configure + build + package (default)

Environment:
  PP_NODE_BUILDER     host (default) or debian12: run in the Debian 12 release builder (needs docker; its build tree
                      defaults to ./build-pp-node-debian12). A release is built there
  PP_NODE_BINARY      pp-node (default) or pp-node-plus. Both build from one configured tree, so configure once
                      and run build / package per binary; each packages into its own OUT_DIR
  PP_NODE_SERVICES / PP_NODE_PLUS_SERVICES
                      the services built into each (;-list, e.g. "ledger;relay;mailbox"; default: the node and plus
                      presets, cmake/PpNodeServices.cmake). A set that is neither preset reports edition custom
  PP_NODE_VERSION / PP_NODE_RELEASE_VERSION  version strings (default: the values in
                      CMakeLists.txt; the old PP_VERSION / PP_RELEASE_VERSION are read in 10.2 only)
  PP_NODE_BUILD_DIR   build tree (default: ./build-pp-node)
  PP_NODE_OUT_DIR     output dir (default: ./dist/pp-node, ./dist/pp-node-plus)
  PP_NODE_JOBS        parallel compile jobs
  PP_API_URL_PROD     prod backend origin compiled in (registration / directory URLs derive
                      from it; empty = none, so set it or the node's config / env for a release)
  PP_API_URL_STAGING  staging backend origin compiled in (empty = none)
  PP_API_URL_DEV      dev backend origin compiled in (empty = none)
  PP_RELAY_ID_PROD    relay id of the prod relay (relay:…): the registration relay's with
                      the compiled URL (unset or empty = pending: not used; or registration.relay_id); its
                      certificate, the node's floor, is config/relay-certs/prod.cert
  PP_RELAY_ID_STAGING relay id of the staging relay (unset or empty = pending); config/relay-certs/staging.cert
  PP_RELAY_ID_DEV     relay id of the dev relay (unset or empty = pending); config/relay-certs/dev.cert
EOF
}

die() {
  echo "error: $*" >&2
  exit 1
}

need_cmd() {
  command -v "$1" >/dev/null 2>&1 || die "missing command: $1"
}

do_configure() {
  need_cmd cmake
  need_cmd ninja
  mkdir -p "${BUILD_DIR}"
  cmake -B "${BUILD_DIR}" -S "${ROOT}" \
    -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DPP_HEADLESS=ON \
    -DPP_NODE_BUILD_TESTS=OFF \
    -DPP_WARNINGS_AS_ERRORS=OFF \
    -DPP_COMPILER_CACHE=ON \
    -DPP_NODE_VERSION="${PROJECT_VERSION}" \
    -DPP_NODE_RELEASE_VERSION="${RELEASE_VERSION}" \
    -DPP_API_URL_PROD="${PP_API_URL_PROD:-}" \
    -DPP_API_URL_STAGING="${PP_API_URL_STAGING:-}" \
    -DPP_API_URL_DEV="${PP_API_URL_DEV:-}" \
    -DPP_RELAY_ID_PROD="${PP_RELAY_ID_PROD:-pending}" \
    -DPP_RELAY_ID_STAGING="${PP_RELAY_ID_STAGING:-pending}" \
    -DPP_RELAY_ID_DEV="${PP_RELAY_ID_DEV:-pending}" \
    ${PP_NODE_SERVICES+-DPP_NODE_SERVICES="${PP_NODE_SERVICES}"} \
    ${PP_NODE_PLUS_SERVICES+-DPP_NODE_PLUS_SERVICES="${PP_NODE_PLUS_SERVICES}"}
}

do_build() {
  need_cmd cmake
  need_cmd strip
  [[ -f "${BUILD_DIR}/build.ninja" || -f "${BUILD_DIR}/CMakeCache.txt" ]] \
    || die "not configured; run configure first"
  # The post-build symbol checks (src/app/CMakeLists.txt) run on the unstripped binary, before the strip below.
  cmake --build "${BUILD_DIR}" --target "${NAME}" -j "${JOBS}"
  local bin="${BUILD_DIR}/src/app/node/${NAME}"
  [[ -x "${bin}" ]] || die "${NAME} binary missing: ${bin}"
  strip --strip-unneeded "${bin}"
  echo "${NAME} needs glibc $(max_symbol "${bin}" GLIBC) and GLIBCXX_$(max_symbol "${bin}" GLIBCXX)" \
    "(Debian 12: ${BASELINE_GLIBC}, ${BASELINE_GLIBCXX})"
}

# The newest version of a symbol set (GLIBC, GLIBCXX) the binary needs.
max_symbol() {
  need_cmd objdump
  objdump -T "$1" | grep -oE "\b$2_[0-9][0-9.]*" | sed "s/^$2_//" | sort -Vu | tail -1
}

# Newer than the baseline?
newer() {
  [[ "$1" != "$2" && "$(printf '%s\n%s\n' "$1" "$2" | sort -V | tail -1)" == "$1" ]]
}

check_baseline() {
  local glibc glibcxx
  glibc="$(max_symbol "$1" GLIBC)"
  glibcxx="$(max_symbol "$1" GLIBCXX)"
  if newer "${glibc}" "${BASELINE_GLIBC}" || newer "${glibcxx}" "${BASELINE_GLIBCXX}"; then
    die "${NAME} needs glibc ${glibc} and GLIBCXX_${glibcxx}, newer than Debian 12's (${BASELINE_GLIBC}, ${BASELINE_GLIBCXX}), so its image and package would not run it. Build in the Debian 12 builder: PP_NODE_BUILDER=debian12 $0 all"
  fi
}

# packaging/pp-node/<file> as pp-node-plus's: its binary name where the file names pp-node's binary or its unit, and
# its own lines, marked `#plus: ` (pp-node's copy keeps them as comments).
# Config, data and user stay pp-node's, so switching a node to pp-node-plus keeps them.
plus_copy() {
  local src="$1" dst="$2"
  sed -e 's#^COPY --chmod=755 pp-node /usr/local/bin/pp-node$#COPY --chmod=755 pp-node-plus /usr/local/bin/pp-node-plus#' \
    -e 's#^ENTRYPOINT \["/usr/local/bin/pp-node", #ENTRYPOINT ["/usr/local/bin/pp-node-plus", #' \
    -e 's#^ExecStart=/usr/bin/pp-node #ExecStart=/usr/bin/pp-node-plus #' \
    -e 's#^Description=Headless mesh node (pp-node)$#Description=Headless mesh node with add-on services (pp-node-plus)#' \
    -e 's@^#plus: @@' \
    "${src}" >"${dst}"
  if grep -qE '^(COPY --chmod=755 pp-node |ENTRYPOINT \["/usr/local/bin/pp-node"|ExecStart=/usr/bin/pp-node )' "${dst}"; then
    die "${src} still names pp-node's binary after the pp-node-plus rename; update plus_copy"
  fi
}

do_package() {
  local bin="${BUILD_DIR}/src/app/node/${NAME}"
  [[ -x "${bin}" ]] || die "${NAME} binary missing; run build first"
  check_baseline "${bin}"
  # The third-party notices of the build, beside the binary (cmake/PpNodeNotices.cmake; CS023): in every package.
  local notices="${BUILD_DIR}/src/app/node/THIRD_PARTY_NOTICES.md"
  [[ -f "${notices}" ]] || die "THIRD_PARTY_NOTICES.md missing beside the binary; run build first"

  local stage="${OUT_DIR}/stage"
  local docker_ctx="${OUT_DIR}/docker"
  local arch
  arch="$(uname -m)"
  case "${arch}" in
    x86_64) arch=amd64 ;;
    aarch64|arm64) arch=arm64 ;;
  esac

  # Emptied, not removed: it may be a mount (the Debian 12 builder mounts an output folder outside the repository).
  mkdir -p "${OUT_DIR}"
  find "${OUT_DIR}" -mindepth 1 -delete
  local dir="${stage}/${NAME}-${RELEASE_VERSION}"
  mkdir -p "${dir}" "${docker_ctx}"

  cp "${bin}" "${dir}/${NAME}"
  cp "${ROOT}/packaging/pp-node/config.json.example" "${dir}/config.json.example"
  cp "${ROOT}/packaging/pp-node/99-pp-node-udp.conf" "${dir}/99-pp-node-udp.conf"
  cp "${notices}" "${dir}/THIRD_PARTY_NOTICES.md"
  if [[ "${NAME}" == pp-node ]]; then
    cp "${ROOT}/packaging/pp-node/pp-node.service" "${dir}/pp-node.service"
  else
    plus_copy "${ROOT}/packaging/pp-node/pp-node.service" "${dir}/${NAME}.service"
    # The presets (docs/PRESETS.md): they turn the relay on, so only the edition with it carries them.
    mkdir -p "${dir}/presets"
    cp "${ROOT}"/packaging/pp-node/presets/*.json "${dir}/presets/"
  fi

  local tarball="${OUT_DIR}/${NAME}-${RELEASE_VERSION}-linux-${arch}.tar.gz"
  tar -C "${stage}" -czf "${tarball}" "${NAME}-${RELEASE_VERSION}"

  cp "${bin}" "${docker_ctx}/${NAME}"
  cp "${ROOT}/packaging/pp-node/config.json.example" "${docker_ctx}/config.json.example"
  cp "${notices}" "${docker_ctx}/THIRD_PARTY_NOTICES.md"
  if [[ "${NAME}" == pp-node ]]; then
    cp "${ROOT}/packaging/pp-node/Dockerfile" "${docker_ctx}/Dockerfile"
  else
    plus_copy "${ROOT}/packaging/pp-node/Dockerfile" "${docker_ctx}/Dockerfile"
  fi

  local deb
  deb="$(make_deb "${bin}" "${dir}/${NAME}.service" "${notices}" "${arch}")"

  ls -lh "${tarball}" "${deb}" "${docker_ctx}/${NAME}"
  echo "tarball=${tarball}"
  echo "deb=${deb}"
  echo "docker_context=${docker_ctx}"
}

# The Debian package (projects/home-node DESIGN § 3): the binary, its unit, the config, the UDP buffer limits, and
# maintainer scripts that add the pp-node user and data folder. The editions conflict (one binary owns the config and
# data), and either replaces the other keeping the data, so switching keeps the node.
make_deb() {
  local bin="$1" unit="$2" notices="$3" arch="$4"
  need_cmd dpkg-deb
  need_cmd dpkg-shlibdeps
  local other=pp-node-plus
  [[ "${NAME}" == pp-node-plus ]] && other=pp-node
  local summary="Headless mesh node (pp-node)"
  [[ "${NAME}" == pp-node-plus ]] && summary="Headless mesh node with add-on services (pp-node-plus)"
  # Debian orders X.Y.Z~rc.1 (and ~dev.<sha>) before X.Y.Z, as the tags are.
  local version="${RELEASE_VERSION//-/\~}"

  local root="${OUT_DIR}/deb/${NAME}"
  rm -rf "${root}"
  install -d "${root}/DEBIAN" "${root}/etc/pp-node" "${root}/usr/lib/systemd/system" "${root}/usr/lib/sysctl.d" \
    "${root}/usr/share/doc/${NAME}"
  install -D -m 0755 "${bin}" "${root}/usr/bin/${NAME}"
  install -m 0644 "${unit}" "${root}/usr/lib/systemd/system/${NAME}.service"
  install -m 0644 "${ROOT}/packaging/pp-node/config.json.example" "${root}/etc/pp-node/config.json"
  install -m 0644 "${ROOT}/packaging/pp-node/99-pp-node-udp.conf" "${root}/usr/lib/sysctl.d/99-pp-node-udp.conf"
  install -m 0644 "${ROOT}/LICENSE" "${root}/usr/share/doc/${NAME}/copyright"
  install -m 0644 "${notices}" "${root}/usr/share/doc/${NAME}/THIRD_PARTY_NOTICES.md"
  local script
  for script in postinst prerm postrm; do
    sed "s/@NAME@/${NAME}/g" "${ROOT}/packaging/pp-node/debian/${script}" >"${root}/DEBIAN/${script}"
    chmod 0755 "${root}/DEBIAN/${script}"
  done
  echo /etc/pp-node/config.json >"${root}/DEBIAN/conffiles"

  # The libraries it links, at the versions it needs, as Debian names them.
  local shlibs tmp
  tmp="$(mktemp -d)"
  mkdir "${tmp}/debian"
  printf 'Source: %s\n\nPackage: %s\nArchitecture: any\n' "${NAME}" "${NAME}" >"${tmp}/debian/control"
  shlibs="$(cd "${tmp}" && dpkg-shlibdeps -O "${bin}" | sed -n 's/^shlibs:Depends=//p')"
  rm -rf "${tmp}"
  [[ -n "${shlibs}" ]] || die "dpkg-shlibdeps found no libraries for ${bin}"
  if command -v dpkg >/dev/null 2>&1; then
    arch="$(dpkg --print-architecture)"
  fi

  cat >"${root}/DEBIAN/control" <<CONTROL
Package: ${NAME}
Version: ${version}
Architecture: ${arch}
Maintainer: people-post <https://github.com/people-post/pp-node>
Installed-Size: $(du -sk --exclude=DEBIAN "${root}" | cut -f1)
Depends: adduser, ${shlibs}
Conflicts: ${other}
Replaces: ${other}
Section: net
Priority: optional
Homepage: https://github.com/people-post/pp-node
Description: ${summary}
 A node of the people-post mesh. Started at install: set its PIN on its page,
 http://<this box>:18518/, from the home network (or set PP_PIN on a server).
CONTROL

  local deb="${OUT_DIR}/${NAME}_${version}_${arch}.deb"
  dpkg-deb --root-owner-group -Zxz --build "${root}" "${deb}" >/dev/null
  echo "${deb}"
}

cmd="${1:-all}"
case "${cmd}" in
  -h|--help|help) usage ;;
  configure) do_configure ;;
  build) do_build ;;
  package) do_package ;;
  all)
    do_configure
    do_build
    do_package
    ;;
  *)
    usage
    die "unknown command: ${cmd}"
    ;;
esac
