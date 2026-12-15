# A node at home — current state

**2026-12-15:** designed and accepted (HN001–HN008), nothing built. The claim (HN005) waits on its pp-specs contract,
with the `pp-relay-v1:` link's relay names; the first loop carries messages through the node, calls as today.

What exists that the phases build on:

- **Packages:** a Linux amd64 tarball and container image, built on Ubuntu 24.04 (`scripts/platform/pp_node_package_linux.sh`,
  `.github/workflows/release.yml`). No arm64 and no Debian package.
- **Start:** the PIN from `--pin` or `PP_PIN`; the identity is created at the first start (`NodeBootstrap`).
- **Certifying:** `pp-node operator request | install | self-certify | link` from a shell (NR012).
- **Status:** `/healthz`, `/status`, `/metrics` on `127.0.0.1:18518`, with an optional bearer token
  (`StatusHttpServer`).
- **Reachability:** the mesh's dial-back probe, run without UPnP (`StartReachabilityProbe(false)`); pp-node builds
  without the mesh's UPnP.
