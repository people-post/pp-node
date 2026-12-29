# Building pp-node

<!-- Moved here with pp-node, 2026-11-28; earlier history is in the repository pp-node came from. -->

## Build

Linux and macOS, CMake 3.24+, a C++20 compiler, `pkg-config` (no X11, SDL, OpenGL or RmlUi: the build is headless):

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j --target pp-node pp-node-plus
ctest --test-dir build -j
```

The binaries are under `build/src/app/node/`, where the configure of an app that pins this repo puts them too (it adds
`src/app/` to its own tree; its scripts and labs find them there). `-DPP_NODE_BUILD_TESTS=OFF` skips the tests.
pp-node's own settings are `PP_NODE_*` (cpp-source-layout CS018): `PP_NODE_BUILD_TESTS`, `PP_NODE_VERSION`,
`PP_NODE_RELEASE_VERSION` and `PP_NODE_CAPABILITIES` replace `PP_BUILD_TESTS`, `PP_VERSION`, `PP_RELEASE_VERSION` and
`PP_CAPABILITIES`. In 10.2 an old name given at
the top level is still read, with a deprecation message, and copied to the new one; 10.3 ignores it. The packaging
script reads the old `PP_VERSION` / `PP_RELEASE_VERSION` environment names in 10.2 too.
The capabilities it builds on are pp-cpp-core's, at the pin ([`cmake/PpPins.cmake`](../cmake/PpPins.cmake)); since
core v3.0.0 the mesh and Amp are added here, after core's common, crypto and mesh types
([`cmake/PpNodeCapabilitiesBuild.cmake`](../cmake/PpNodeCapabilitiesBuild.cmake): `PpCppAmp`, then `PpCppMesh`), and
the `node` capability is this repo's ([`docs/services/hosting.md`](services/hosting.md));
`-DPP_CPP_CORE_SOURCE_DIR=<checkout>`, `-DPP_LEDGER_SOURCE_DIR=<checkout>` or `-DPP_SIBLINGS_DIR=..` build with local
checkouts.

**UDP buffers (host):** a node asks for 8 MiB socket buffers so bursts wait in the kernel instead of being dropped; Linux grants at most `net.core.rmem_max` / `wmem_max` (default 208 KiB). Install [`packaging/pp-node/99-pp-node-udp.conf`](../packaging/pp-node/99-pp-node-udp.conf) in `/etc/sysctl.d/` (for Docker, on the host); `pp_udp_receive_buffer_bytes` on `/metrics` shows what the node got.

A packaged build (release flags, no tests, warnings not errors): `scripts/platform/pp_node_package_linux.sh configure`
(below); a release's is made in the Debian 12 builder (`PP_NODE_BUILDER=debian12`; [RELEASE § The Debian 12
baseline](RELEASE.md#the-debian-12-baseline)).

**An app's desktop tree** that pins this repo also builds **`pp-node`** from the pin (same node runtime). It must stay **UI-free** even when SDL/RmlUi are configured for the app: it links the headless `pp_core_*` libraries (product, platform, people, net) and `pp_node_hosting`, and never the desktop's `pp_foundation_platform` / `pp_foundation_data` / `pp_gui` / `pp_lib_media` or `pp_core_runtime_app`. CMake enforces this via `pp_node_assert_no_ui_dependencies` + a post-link symbol check in [`src/app/CMakeLists.txt`](../src/app/CMakeLists.txt). Beyond UI-free, its first-party closure is an **allowlist** (`pp_node_assert_link_allowlist`, `PP_NODE_LINK_ALLOWLIST` in [`cmake/PpNodeNoUiDeps.cmake`](../cmake/PpNodeNoUiDeps.cmake)): the headless `pp_core_*` libraries, the node app's own `pp_app_node` and `pp_node_hosting`, the libraries of the binary's services ([`cmake/PpNodeServices.cmake`](../cmake/PpNodeServices.cmake); `pp_node_ledger`, `pp_node_relay`, `pp_node_mailbox`), the Amp / common / crypto / mesh siblings (not `pp_mesh_testing`), and pp-ledger. Any other `pp_*` target fails configure — widening the node is a deliberate edit to that list.

**Two tiers** (projects/node-relay NR001). **`pp-node`** is the core every node runs: it helps the mesh (circuit and media relay, DHT, directory) and holds nothing for anyone. The ledger role is part of the core, and it runs only when asked (`--ledger-role`); `PP_WITH_LEDGER=OFF` builds without it. **`pp-node-plus`** is pp-node plus the **add-on services**: services that keep data or act for accounts and that an owner offers. The first are the **relay role** (`include/node/relay/`, `src/relay/`: with it on, the node is a relay that accounts register with; off until `node.relay.enabled`) and the **mailbox**, a service the relay serves (`include/node/mailbox/`, `src/mailbox/`: its settings and store, `node.mailbox.*`; [CONFIGURATION § pp-node services](CONFIGURATION.md#pp-node-services-node); NR3 adds the protocol), and the **store**, another (`include/node/store/`, `src/store/`: blobs accounts hold, `node.store.*`; projects/store). Each service has headers in `include/node/<service>/` and sources in `src/<service>/` (`node.<service>` in the config, `<profile dir>/<service>/` on disk; its docs stay in `capabilities/<service>/docs/`). **Services are chosen at compile time** ([`cmake/PpNodeServices.cmake`](../cmake/PpNodeServices.cmake)): `-DPP_NODE_SERVICES=…` for pp-node (default the `node` preset, `ledger`) and `-DPP_NODE_PLUS_SERVICES=…` for pp-node-plus (default `plus`, `ledger;relay;mailbox;store`). Any set builds; a service that needs another fails configure without it. Nothing on the wire, on disk or in the config names a set, so a service can move between the presets (NR001). Both binaries are built from the same sources, commit and version, each with its own image. Configure once and build both (`--target pp-node-plus`; an app's desktop tree builds it only when asked). `/status` says which set answers (`edition`: `node`, `plus` or `custom`; `services`; `dormant`, the services this build lacks whose data is in the profile, kept and not served), and so does the `pp-node.build` log line. Builds may share a data folder one at a time, never at once (NR001's four rules). The default node stays small, and CI's `node-editions` job checks it on every PR that touches what it is built from:

- **Each binary links exactly its set.** Each service is a library of its own, code in its own namespace (`pp::node::<service>`) and `PP_NODE_HAS_<SERVICE>` on its library, which starts it in the binary that links it. A binary's link allowlist adds only its set's libraries (`EXTRA`). A post-link symbol check (`pp_node_add_symbol_check`, [`cmake/CheckSymbols.cmake`](../cmake/CheckSymbols.cmake)) fails a binary that has a service outside its set, or lacks one in it. CI also builds the default node with no service and with each alone. It runs on the unstripped binary and needs `nm` (not MSVC).
- **Its size.** [`scripts/check/check_node_size.sh`](../scripts/check/check_node_size.sh) holds the stripped binary and what the image COPYs in to budgets (12 MiB each); the OS layers are reported, not budgeted. Raise one only in the PR that needs it, and say why there. A Release build on Linux links only what its binaries reach: the top-level [`CMakeLists.txt`](../CMakeLists.txt) puts every function and object in a section of its own (`-ffunction-sections -fdata-sections`, the pinned libraries' code too) and the linker drops each section nothing refers to (`--gc-sections`). The package build, the labs and CI's Release builds all build this way; a Debug build does not. Code reached only by a name the linker cannot see would be dropped wrongly; pp-node and its pins have none (no `dlsym`, no section walked by `__start_`/`__stop_`; SQLite's extension loading is built out).
- Both editions are built in the Debian 12 builder on amd64 and arm64, as a release builds them; their Debian packages install, replace each other and purge on a clean Debian 12, and both images are built (not pushed) and pass the L0 smoke (`pp_node_image_smoke.sh --expect-edition node|plus --expect-services …`), and the packaged default binary passes the DHT smoke (`pp_node_dht_smoke.sh`). Releases ship both editions ([RELEASE.md](RELEASE.md#artifacts)).

```bash
export PP_NODE_BUILDER=debian12      # the release builder (docker); without it the host's compiler, whose binary
                                     # must still run on Debian 12 for the package step
scripts/platform/pp_node_package_linux.sh all                                   # pp-node → dist/pp-node/
PP_NODE_BINARY=pp-node-plus scripts/platform/pp_node_package_linux.sh build     # same tree
PP_NODE_BINARY=pp-node-plus scripts/platform/pp_node_package_linux.sh package   # → dist/pp-node-plus/
PP_NODE_SERVICES="ledger;relay;mailbox" scripts/platform/pp_node_package_linux.sh all    # a custom pp-node
scripts/check/check_node_size.sh dist/pp-node/docker/pp-node [<pp-node image>]
```

```bash
cmake --build build -j --target pp-node
PP_NODE_AMP_UDP_PORT=18517 ./build/src/app/node/pp-node --pin "$PP_PIN"
```

- Config: `--config` / `PP_CONFIG` only (packaging passes `/etc/pp-node/config.json`); without one the node runs on defaults and env — it never reads the desktop app's config of the same user. Logs at `info` (`--log-level` / `PP_NODE_LOG_LEVEL`; `--debug`).
- PIN via `--pin` or `PP_PIN` (required). Deploy overlays (`PP_NODE_AMP_UDP_PORT`, `PP_NODE_DATA_DIR`, caps, …) follow **CLI → env → config file**; see [CONFIGURATION.md](CONFIGURATION.md#pp-node-deploy-overlays).
- Amp UDP listen is controlled by `mesh.amp_udp_port` / `PP_NODE_AMP_UDP_PORT` (0 = ephemeral; org seed should pin **443**).
- Dial-back protocol `/pp-mesh/reach/1.0.0` is enabled for reachability probes (feeds phase **nr**).
- **Status HTTP** (long-running mode): default `127.0.0.1:18518` with `GET /healthz` and `GET /status` (JSON), and `GET /metrics` (Prometheus text for operator scraping). Separate from the Amp UDP listen port. For console / probes, set `PP_NODE_STATUS_ADDR=0.0.0.0:18518` (ADDR alone is enough) and publish host port **18518**:
  ```bash
  curl -sS http://127.0.0.1:18518/healthz
  curl -sS http://127.0.0.1:18518/status
  curl -sS http://127.0.0.1:18518/metrics
  ```
  - `--status-addr host:port` or `PP_NODE_STATUS_ADDR` (empty disables; default loopback)
  - `--status-token` / `PP_NODE_STATUS_TOKEN` optional Bearer auth (gates both endpoints)
  - `/status` also carries the owner's status (projects/home-node HN006): `version`, `started_at_ms`, `update_due`
    (a sentence, only when one is), `in_use` (`accounts`, `messages_held`, `calls_now`, `calls_today`, `relayed_bytes_today`: each
    only while it can be read) and, on a relay with an owner, `payment` (`price_minor`, `currency`, `network`,
    `can_take_payment`, `why_not`, `networks`). The home page says the same in words.
  - It runs on pp-cpp-core's HTTP library (`pp::http`). A request must arrive within 5 s of its first byte (408 after),
    take at most 16 KiB (431 for headers over it, 413 for a body; a control body at most 1 KiB), and gets one answer
    per connection (`Connection: close`). Four requests are served at once; a connection while all four are busy is
    closed at once. A silent connection is closed after 5 s.
  - One-shot `pp-node --status` still prints reachability JSON and exits. It boots the node's own identity, so while a node runs on the same data dir it refuses (next point); ask the running node with `curl …/status` instead
- **Third-party notices** (pp-specs cpp-source-layout CS023): the configure joins this repository's
  `THIRD_PARTY_NOTICES.md` with that of every repository the build fetched at its pin into
  `<build>/src/app/node/THIRD_PARTY_NOTICES.md` (`cmake/PpNodeNotices.cmake`; pp-specs, which nothing ships, is left
  out). Every package carries it and `pp-node --third-party-notices` prints the same text; a fetched repository
  without the file fails the configure
- **One node per data folder at a time** (projects/node-relay NR001): a node holds `<data dir>/pp-node.lock` (POSIX `flock`, Windows `LockFileEx`) for its life, and a second process on the same folder — another node, or `--status` — exits at once with `another pp-node is running on <data dir>`. Two would run one identity twice on the mesh and write the same sealed files. The OS drops the lock when the process ends, a crash or `kill -9` included, so there is never a stale lock to clear. Different builds may use the same folder in turn, one at a time
- **Ledger role** (pp-ledger platform-integration pi4): `--ledger-role relay|miner` (or `PP_NODE_LEDGER_ROLE`) runs one pp-ledger role on the node's mesh runtime, with the node's identity and address, from `--ledger-dir` (default `<profile data dir>/ledger`: pp-ledger's own `config.json`, keys and data). A first run with no `config.json` writes pp-ledger's template and exits with what to fill in; the role advertises the ledger's protocols while it serves them, and stops before the mesh. Built when `PP_WITH_LEDGER` is on (the default, but not on mobile): pp-ledger comes from [`cmake/PpLedger.cmake`](../cmake/PpLedger.cmake) (pinned in `cmake/PpPins.cmake`; `-DPP_LEDGER_SOURCE_DIR=…` for a local checkout), linked only by `pp_node_ledger` (`capabilities/ledger`, a node service in both pp-node presets). Smoke: the app's lab driver, `run --suite ledger` (N-LEDGER, `scripts/test/pp_node_ledger_smoke.sh` here).
- Sketches / release packaging: [`packaging/pp-node/`](../packaging/pp-node/), [`scripts/platform/pp_node_package_linux.sh`](../scripts/platform/pp_node_package_linux.sh).
- **Image smoke (L0/L1/L2 N-FANOUT):** [`packaging/pp-node/IMAGE_SMOKE.md`](../packaging/pp-node/IMAGE_SMOKE.md). The lab driver is in the app that pins this repo (`run --suite node|cap|soak|chaos|call-hop|msg-call-hop|mix` / `stop` / `clear`; loopback thin client, no Docker: `--suite call|conflict|msg-call`): it finds this repo at the app's pin, or `PP_NODE_ROOT`. Thin smokes: `pp_node_image_smoke.sh`, `pp_node_relay_smoke.sh`, `pp_node_fanout_smoke.sh`, `pp-node-probe`. Purpose IDs: [TESTING.md](TESTING.md).
- **Releases** come from this repo: `vX.Y.Z-rc.N` and `vX.Y.Z` on `release/X.Y`, cut from `main` ([`release.yml`](../.github/workflows/release.yml), [RELEASE.md](RELEASE.md)). The apps' releases are their own.
- **Release CI** builds both editions on Debian 12 for amd64 and arm64, attaches their tarballs and Debian packages to the **pp-node** GitHub Release, pushes one GHCR manifest per edition, and runs the L0 smoke on each image and architecture.
- Local packages + image smoke (any Linux with docker):

```bash
PP_NODE_BUILDER=debian12 PP_NODE_RELEASE_VERSION=0.0.0-local scripts/platform/pp_node_package_linux.sh all
<the app's lab driver> run --suite node   # hop + L0/L1/N-FANOUT/N-CAP N=4
# or manual compose + ./scripts/test/pp_node_relay_smoke.sh
```

  The image is `debian:12-slim`; the package step refuses a binary that needs a newer glibc than Debian 12's.

## Adding pp-node to another project

Another project may add pp-node's root (pp-specs cpp-source-layout CS013–CS019) for its libraries: the node's services
(`pp::node_relay`, `pp::node_mailbox`, `pp::node_store`, `pp::node_ledger`) and what a node hosts (`pp::node_hosting`), with pp-cpp-core's
capabilities below them. Add it at a library tag (`lib-vX.Y.Z`, [RELEASE § Library tags](RELEASE.md#library-tags)), with
`pp_pin` and `pp_pin_make_available` (pp-cpp-common's `cmake/PpFetchPin.cmake`), `FetchContent` or `add_subdirectory`:

```cmake
include(FetchContent)
FetchContent_Declare(pp_node
  GIT_REPOSITORY https://github.com/people-post/pp-node.git
  GIT_TAG lib-vX.Y.Z)
set(PP_NODE_CAPABILITIES node) # what a node hosts alone; leave it out for all of pp-node's libraries
FetchContent_MakeAvailable(pp_node)
target_link_libraries(your_target PRIVATE pp::node_hosting)
```

What it needs and what it reads:

- **CMake** 3.24 or newer.
- **Languages:** C and C++ (`project()` must enable both). **C++20.** On Windows x64, pp-cpp-crypto's BoringSSL
  assembles with NASM (`ASM_NASM`); without it BoringSSL builds without assembly.
- **Systems:** its libraries build on Linux, macOS and Windows; the binaries (`PP_NODE_BUILD_APPS`) on Linux and macOS.
- **Windows:** pp-node chooses no MSVC runtime library, `_WIN32_WINNT` or source encoding of its own; the consumer's
  apply. googletest, when pp-node adds it, uses the shared runtime (`/MD`).
- **Pins:** its dependencies at the tags in [`cmake/PpPins.cmake`](../cmake/PpPins.cmake). A pin the consumer made first
  keeps its tag (a newer one here prints a warning naming both); `pp_pins_from(pp-node)` takes pp-node's set for
  everything below it, the set its CI tested. `-D<PREFIX>_GIT_TAG`, `-D<PREFIX>_SOURCE_DIR` and `-DPP_SIBLINGS_DIR` are
  the consumer's.
- **Options** (each `PP_NODE_*` is pp-node's own; the defaults are as another project's):
  - `PP_NODE_BUILD_APPS`, `PP_NODE_BUILD_TESTS`, `PP_NODE_BUILD_LAB`: off (on only as the top-level project). The
    binaries go to `<pp-node's binary folder>/src/app/node`; the tests come with pp-cpp-core's capabilities' own.
  - `PP_NODE_CAPABILITIES`: which of pp-node's capabilities to build, each with what is below it (default
    `product;node;relay;mailbox;store;ledger`; pp-specs mesh-node-boundary MB008). Ask for what you link: `node` alone
    for `pp::node_hosting`, which then brings no relay, mailbox, store, ledger role, SQLite or pp-ledger. Inside pp-node's folder it
    is what pp-cpp-core's root reads as `PP_CAPABILITIES`; the consumer's own `PP_CAPABILITIES` is not read there and
    stays the consumer's. The binaries need `product`, `node`, `relay` and `mailbox`. `PP_WITH_LEDGER` (default on): the
    ledger role, which adds pp-ledger. As the top-level project, a `PP_CAPABILITIES` given is read as
    `PP_NODE_CAPABILITIES` in 10.2 only, with a deprecation message.
  - `PP_HEADLESS`: the build's, if the consumer set it; otherwise pp-node's directory builds headless (no cache value
    is set). The binaries need it on.
  - `PP_NODE_VERSION`, `PP_NODE_RELEASE_VERSION`: pp-node's version. pp-cpp-core's product capability names the app's
    version, `PP_VERSION` / `PP_RELEASE_VERSION`, the consumer's when it sets them.
  - pp-cpp-core's `PP_WARNINGS_AS_ERRORS` (default on) also reaches pp-node's targets; inside pp-node's folder its
    `PP_CORE_TESTING` (the testing setup pp-node's tests use) is `PP_NODE_BUILD_TESTS`, and its `PP_CORE_BUILD_TESTS`
    is off: core's own tests run in core's CI, not pp-node's.
- **Shared libraries:** googletest (`GTest::gtest`, with the tests only), sqlite (`SQLite::SQLite3`, with the relay or
  the mailbox) and zlib (`ZLIB::ZLIB`, pp-cpp-core's) come from pp-cpp-third-party, each from that library's module
  alone and only if the build has none yet. A consumer's own copy must be visible where pp-node is added (defined in
  the same directory or a parent, or `IMPORTED GLOBAL`), or pp-node does not see it and adds its own.
- pp-node forces no cache value and adds no directory-wide definitions to the consumer's scope. Its own settings are
  its `PP_NODE_*` names and `PP_WITH_LEDGER`; the others it reads are the build's (the pins',
  `PP_HEADLESS`). pp-cpp-core's root module, which pp-node includes, forces none either (since core v6.0.0): the build
  type is the consumer's, and curl's options stay in curl's folder.

CI's `consumer` job configures [`cmake/consumers/library`](../cmake/consumers/library/CMakeLists.txt), a project that
defines its own googletest and zlib first and then adds this repository this way, and fails if pp-node adds a binary,
a test or a second copy of either. It also builds [`cmake/consumers/hosting`](../cmake/consumers/hosting/CMakeLists.txt),
which asks for `node` alone and fails if pp-node builds more or hosting does not link on its own.
