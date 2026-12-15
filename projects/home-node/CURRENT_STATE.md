# A node at home — current state

**2026-12-15:** designed and accepted (HN001–HN008); hn1 (packages) built. The claim (HN005) waits on its pp-specs
contract, with the `pp-relay-v1:` link's relay names; the first loop carries messages through the node, calls as today.

What exists that the phases build on:

- **Packages (hn1):** both editions for amd64 and arm64, built in the Debian 12 builder (`PP_NODE_BUILDER=debian12`
  `scripts/platform/pp_node_package_linux.sh`, `.github/workflows/release.yml`): tarballs, Debian packages and one
  image manifest per edition on `debian:12-slim`; `packaging/pp-node/docker-compose.home.yml` runs pp-node-plus with
  the host's network. A new Debian install is not started until its PIN is set (first-run mode is hn2's). CI's
  `node-editions` builds and checks it all on both architectures.
- **Start:** the PIN from `--pin` or `PP_PIN`; the identity is created at the first start (`NodeBootstrap`).
- **Certifying:** `pp-node operator request | install | self-certify | link` from a shell (NR012).
- **Status:** `/healthz`, `/status`, `/metrics` on `127.0.0.1:18518`, with an optional bearer token
  (`StatusHttpServer`).
- **Reachability:** the mesh's dial-back probe, run without UPnP (`StartReachabilityProbe(false)`); pp-node builds
  without the mesh's UPnP.
