# Building pp-node

<!-- Moved from pp-browser's docs/ops with pp-node (capability-repos CR028), 2026-11-28; earlier history is pp-browser's. -->

## Build

Linux and macOS, CMake 3.24+, a C++20 compiler, `pkg-config` (no X11, SDL, OpenGL or RmlUi: the build is headless):

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j --target pp-node pp-node-plus
ctest --test-dir build -j
```

The binaries are under `build/src/app/node/`, where pp-browser's configure puts them too (it pins this repo and adds
`src/app/` to its own tree; its scripts and labs find them there). `-DPP_BUILD_TESTS=OFF` skips the tests.
The capabilities it builds on are pp-cpp-core's, at the pin ([`cmake/PpPins.cmake`](../cmake/PpPins.cmake)); since
core v3.0.0 the mesh and Amp are added here, after core's common, crypto and mesh types
([`cmake/PpNodeCapabilitiesBuild.cmake`](../cmake/PpNodeCapabilitiesBuild.cmake): `PpCppAmp`, then `PpCppMesh`), and
the `node` capability is this repo's ([`docs/services/hosting.md`](services/hosting.md); pp-dude capability-repos CR031
step 7);
`-DPP_CPP_CORE_SOURCE_DIR=<checkout>`, `-DPP_LEDGER_SOURCE_DIR=<checkout>` or `-DPP_SIBLINGS_DIR=..` build with local
checkouts.

**UDP buffers (host):** a node asks for 8 MiB socket buffers so bursts wait in the kernel instead of being dropped; Linux grants at most `net.core.rmem_max` / `wmem_max` (default 208 KiB). Install [`packaging/pp-node/99-pp-node-udp.conf`](../packaging/pp-node/99-pp-node-udp.conf) in `/etc/sysctl.d/` (for Docker, on the host); `pp_udp_receive_buffer_bytes` on `/metrics` shows what the node got. Measurements: [STRESS_LAB.md](https://github.com/people-post/pp-dude/blob/main/docs/ops/STRESS_LAB.md).

A packaged build (release flags, no tests): `scripts/platform/pp_node_package_linux.sh configure` (below).

**pp-browser's desktop tree** also builds **`pp-node`** from this repo's pin (same node runtime). It must stay **UI-free** even when SDL/RmlUi are configured for `pp-browser`: it links the headless `pp_core_*` libraries (product, platform, people, net) and `pp_node_hosting`, and never the desktop's `pp_foundation_platform` / `pp_foundation_data` / `pp_gui` / `pp_lib_media` or `pp_core_runtime_app`. CMake enforces this via `pp_node_assert_no_ui_dependencies` + a post-link symbol check in [`src/app/CMakeLists.txt`](../src/app/CMakeLists.txt). Beyond UI-free, its first-party closure is an **allowlist** (`pp_node_assert_link_allowlist`, `PP_NODE_LINK_ALLOWLIST` in [`cmake/PpNodeNoUiDeps.cmake`](../cmake/PpNodeNoUiDeps.cmake)): the headless `pp_core_*` libraries, the node app's own `pp_app_node` and `pp_node_hosting`, the libraries of the binary's services ([`cmake/PpNodeServices.cmake`](../cmake/PpNodeServices.cmake); `pp_node_ledger`, `pp_node_relay`, `pp_node_mailbox`), the Amp / common / crypto / mesh siblings (not `pp_mesh_testing`), and pp-ledger. Any other `pp_*` target fails configure — widening the node is a deliberate edit to that list.

**Two tiers** (projects/node-relay NR001). **`pp-node`** is the core every node runs: it helps the mesh (circuit and media relay, DHT, directory) and holds nothing for anyone. The ledger role is part of the core, and it runs only when asked (`--ledger-role`); `PP_BROWSER_WITH_LEDGER=OFF` builds without it. **`pp-node-plus`** is pp-node plus the **add-on services**: services that keep data or act for accounts and that an owner offers. The first are the **relay role** (`include/node/relay/`, `src/relay/`: with it on, the node is a relay that accounts register with; off until `node.relay.enabled`) and the **mailbox**, a service the relay serves (`include/node/mailbox/`, `src/mailbox/`: its settings and store, `node.mailbox.*`; [CONFIGURATION § pp-node services](CONFIGURATION.md#pp-node-services-node); NR3 adds the protocol). File storage comes later (NR010). Each service has headers in `include/node/<service>/` and sources in `src/<service>/` (`node.<service>` in the config, `<profile dir>/<service>/` on disk; its docs stay in `capabilities/<service>/docs/`). **Services are chosen at compile time** ([`cmake/PpNodeServices.cmake`](../cmake/PpNodeServices.cmake)): `-DPP_NODE_SERVICES=…` for pp-node (default the `node` preset, `ledger`) and `-DPP_NODE_PLUS_SERVICES=…` for pp-node-plus (default `plus`, `ledger;relay;mailbox`). Any set builds; a service that needs another fails configure without it. Nothing on the wire, on disk or in the config names a set, so a service can move between the presets (NR001). Both binaries are built from the same sources, commit and version, each with its own image. Configure once and build both (`--target pp-node-plus`; pp-browser's desktop tree builds it only when asked). `/status` says which set answers (`edition`: `node`, `plus` or `custom`; `services`; `dormant`, the services this build lacks whose data is in the profile, kept and not served), and so does the `pp-node.build` log line. Builds may share a data folder one at a time, never at once (NR001's four rules). The default node stays small, and CI's `node-editions` job checks it on every PR that touches what it is built from:

- **Each binary links exactly its set.** Each service is a library of its own, code in its own namespace (`pp::node::<service>`) and `PP_NODE_HAS_<SERVICE>` on its library, which starts it in the binary that links it. A binary's link allowlist adds only its set's libraries (`EXTRA`). A post-link symbol check (`pp_node_add_symbol_check`, [`cmake/CheckSymbols.cmake`](../cmake/CheckSymbols.cmake)) fails a binary that has a service outside its set, or lacks one in it. CI also builds the default node with no service and with each alone. It runs on the unstripped binary and needs `nm` (not MSVC).
- **Its size.** [`scripts/check/check_node_size.sh`](../scripts/check/check_node_size.sh) holds the stripped binary (14 MiB) and what the image COPYs in (15 MiB) to budgets; the OS layers are reported, not budgeted. Raise one only in the PR that needs it, and say why there.
- Both images are built (not pushed) and pass the L0 smoke (`pp_node_image_smoke.sh --expect-edition node|plus --expect-services …`). A `pp-node-plus` release is NR5's.

```bash
scripts/platform/pp_node_package_linux.sh all                                   # pp-node → dist/pp-node/
PP_NODE_BINARY=pp-node-plus scripts/platform/pp_node_package_linux.sh build     # same tree
PP_NODE_BINARY=pp-node-plus scripts/platform/pp_node_package_linux.sh package   # → dist/pp-node-plus/
PP_NODE_SERVICES="ledger;relay;mailbox" scripts/platform/pp_node_package_linux.sh all    # a custom pp-node
scripts/check/check_node_size.sh dist/pp-node/docker/pp-node [<pp-node image>]
```

```bash
cmake --build build -j --target pp-node
PP_NODE_AMP_UDP_PORT=18517 ./build/src/app/node/pp-node --pin "$PP_BROWSER_PIN"
```

- Config: `--config` / `PP_BROWSER_CONFIG` only (packaging passes `/etc/pp-node/config.json`); without one the node runs on defaults and env — it never reads the desktop app's config of the same user. Logs at `info` (`--log-level` / `PP_NODE_LOG_LEVEL`; `--debug`).
- PIN via `--pin` or `PP_BROWSER_PIN` (required). Deploy overlays (`PP_NODE_AMP_UDP_PORT`, `PP_NODE_DATA_DIR`, caps, …) follow **CLI → env → config file**; see [CONFIGURATION.md](CONFIGURATION.md#pp-node-deploy-overlays).
- Amp UDP listen is controlled by `mesh.amp_udp_port` / `PP_NODE_AMP_UDP_PORT` (0 = ephemeral; org seed should pin **443**).
- Dial-back protocol `/pp-mesh/reach/1.0.0` is enabled for reachability probes (feeds phase **nr**).
- **Status HTTP** (long-running mode): default `127.0.0.1:18518` with `GET /healthz` and `GET /status` (JSON), and `GET /metrics` (Prometheus text for operator scraping — [NODE_METRICS.md](https://github.com/people-post/pp-dude/blob/main/docs/contracts/NODE_METRICS.md)). Separate from the Amp UDP listen port. For console / probes, set `PP_NODE_STATUS_ADDR=0.0.0.0:18518` (ADDR alone is enough) and publish host port **18518**:
  ```bash
  curl -sS http://127.0.0.1:18518/healthz
  curl -sS http://127.0.0.1:18518/status
  curl -sS http://127.0.0.1:18518/metrics
  ```
  - `--status-addr host:port` or `PP_NODE_STATUS_ADDR` (empty disables; default loopback)
  - `--status-token` / `PP_NODE_STATUS_TOKEN` optional Bearer auth (gates both endpoints)
  - One-shot `pp-node --status` still prints reachability JSON and exits. It boots the node's own identity, so while a node runs on the same data dir it refuses (next point); ask the running node with `curl …/status` instead
- **One node per data folder at a time** (projects/node-relay NR001): a node holds `<data dir>/pp-node.lock` (POSIX `flock`, Windows `LockFileEx`) for its life, and a second process on the same folder — another node, or `--status` — exits at once with `another pp-node is running on <data dir>`. Two would run one identity twice on the mesh and write the same sealed files. The OS drops the lock when the process ends, a crash or `kill -9` included, so there is never a stale lock to clear. Different builds may use the same folder in turn, one at a time
- **Ledger role** (pp-ledger platform-integration pi4): `--ledger-role relay|miner` (or `PP_NODE_LEDGER_ROLE`) runs one pp-ledger role on the node's mesh runtime, with the node's identity and address, from `--ledger-dir` (default `<profile data dir>/ledger`: pp-ledger's own `config.json`, keys and data). A first run with no `config.json` writes pp-ledger's template and exits with what to fill in; the role advertises the ledger's protocols while it serves them, and stops before the mesh. Built when `PP_WITH_LEDGER` is on (the default, but not on mobile): pp-ledger comes from [`cmake/PpLedger.cmake`](../cmake/PpLedger.cmake) (pinned in `cmake/PpPins.cmake`; `-DPP_LEDGER_SOURCE_DIR=…` for a local checkout), linked only by `pp_node_ledger` (`capabilities/ledger`, a node service in both pp-node presets). Smoke: pp-browser's `pp_local_test.sh run --suite ledger` (N-LEDGER, `scripts/test/pp_node_ledger_smoke.sh` here).
- Sketches / release packaging: [`packaging/pp-node/`](../packaging/pp-node/), [`scripts/platform/pp_node_package_linux.sh`](../scripts/platform/pp_node_package_linux.sh).
- **Image smoke (L0/L1/L2 N-FANOUT):** [`packaging/pp-node/IMAGE_SMOKE.md`](../packaging/pp-node/IMAGE_SMOKE.md). The lab driver is pp-browser's [`scripts/test/pp_local_test.sh`](https://github.com/people-post/pp-dude/blob/main/scripts/test/pp_local_test.sh) (`run --suite node|cap|soak|chaos|call-hop|msg-call-hop|mix` / `stop` / `clear`; loopback thin client, no Docker: `--suite call|conflict|msg-call`): it finds this repo at pp-browser's pin, or `PP_NODE_ROOT`. Thin smokes: `pp_node_image_smoke.sh`, `pp_node_relay_smoke.sh`, `pp_node_fanout_smoke.sh`, `pp-node-probe`. Purpose IDs: [TESTING.md](TESTING.md). Doctrine (tiers / layers): [`TESTING.md`](https://github.com/people-post/pp-dude/blob/main/docs/architecture/TESTING.md).
- **Releases** come from this repo: `vX.Y.Z-rc.N` and `vX.Y.Z` on `release/X.Y`, cut from `main` ([`release.yml`](../.github/workflows/release.yml), [RELEASE.md](RELEASE.md)). pp-browser's app releases are its own.
- **Release CI** builds on Ubuntu 24.04 (same family as `ubuntu:24.04` image), attaches a Linux tarball to the **pp-node** GitHub Release, pushes GHCR, and runs L0 smoke.
- Local tarball + image smoke (on Ubuntu 24.04):

```bash
sudo apt-get install -y cmake ninja-build ccache pkg-config
PP_RELEASE_VERSION=0.0.0-local bash scripts/platform/pp_node_package_linux.sh all
../pp-dude/scripts/test/pp_local_test.sh run --suite node   # from pp-browser: hop + L0/L1/N-FANOUT/N-CAP N=4
# or manual compose + ./scripts/test/pp_node_relay_smoke.sh
```

  Keep build host and image on the same Ubuntu 24.04 family so glibc matches.
