# Agent guide for pp-node

Read the [common agent guide](https://github.com/people-post/pp-specs/blob/main/agents/COMMON.md) first. This file adds
what is specific to this repository.

## What this repository is

The headless node of the mesh, two binaries from one source tree: `pp-node` (seeds, parking, circuit and media relay,
the DHT, a pp-ledger role when asked) and `pp-node-plus` (that plus the add-on services: the relay role and its
mailbox). It is also a library: what a node hosts (`pp::node_hosting`) and each service (`pp::node_<service>`), headers
under `include/node/`, which an app links. It does not own the mesh, Amp, the ledger or the shared contracts; it hosts
them.

## What it builds on

All pinned in [`cmake/PpPins.cmake`](cmake/PpPins.cmake):

- pp-cpp-common: the runtime, JSON, logging, `PpFetchPin`;
- pp-cpp-crypto: keys, PeerIds, sealing;
- pp-cpp-mesh-types, pp-cpp-amp, pp-cpp-mesh: the mesh's vocabulary, the Amp links, the mesh host and its services;
- pp-cpp-core: base, product, people, payment, net, and the testing setup;
- pp-ledger (`lib-v*`): the ledger role's library;
- pp-cpp-third-party: sqlite (the mailbox's store) and googletest;
- pp-specs: the shared contracts' frozen vectors, for tests.

## Docs

- [README.md](README.md): the layout and the build in short.
- [docs/BUILD.md](docs/BUILD.md): read first. Configure options, the two editions, the service sets, packaging, the
  status HTTP, the data-folder lock.
- [docs/CONFIGURATION.md](docs/CONFIGURATION.md): config file, env overlays, the relay identity.
- [docs/RELEASE.md](docs/RELEASE.md): the two tag lines, candidates and releases, internal builds, artifacts.
- [docs/TESTING.md](docs/TESTING.md): the test tiers and the purposes (`N-*`); `docs/services/` describes each service.
- [docs/METRICS.md](docs/METRICS.md): the `/metrics` series (a contract); [docs/STRESS_LAB.md](docs/STRESS_LAB.md): one node under load, measured.
- `projects/`: home-node, node-lab, node-relay, node-services ([index](projects/README.md)).

## Build, test and checks

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build && ctest --test-dir build -j8
scripts/platform/pp_node_package_linux.sh all        # a packaged binary, tarball and image context (docs/BUILD.md)
tools/lab/run.sh build/src/app/node <scenarios>      # the node lab: real binaries behind NATs (tools/lab/README.md)
```

Before a pull request, the lint job's checks:

```bash
python3 scripts/check/check_capability_edges.py
python3 scripts/check/check_test_subdirs.py
./scripts/check/check_core_cmake_copies.sh
./scripts/check/check_private_infra.sh
./scripts/check/check_release_pins.sh
python3 scripts/check/check_log_text.py              # ids and addresses in logs through their helpers (CS029, CS031)
./scripts/check/check_format.sh                      # clang-format 23.1.5
```

CI builds and tests on Linux and macOS, and on Windows the libraries and their tests. It packages both editions,
builds their images and runs the image smoke, and configures every supported mode. It also builds an app-like consumer
(`cmake/consumers/`). `required` gathers the jobs. `lab-nightly` runs the node lab on `main`.

## Rules here

- **Binaries on Linux and macOS only.** On Windows only the libraries build (`-DPP_NODE_BUILD_APPS=OFF`; configure
  refuses otherwise), as an app builds them there. iOS and Android never build this tree's binaries.
- **Two tag lines.** `lib-vX.Y.Z` on `main` is the library an app pins: semver on `include/node/` and the `pp::node*`
  targets, tagged on the merge commit of a green pull request; no file holds that version. `vX.Y.Z` on `release/X.Y`
  is the product, and its tags are the maintainers'. `PP_NODE_VERSION` in `CMakeLists.txt` is the product line `main`
  builds; release tooling reads its `set(PP_NODE_VERSION "X.Y.Z" …)` line, so keep that form.
- **The released wire.** A change on the wire or on disk holds against released nodes and apps: run the node lab's
  mixed-version scenarios (`--old-seat`, `--old-client`; `N-VERSIONS`) with it.
- **What a binary links is checked.** The capability gate (`scripts/check/check_capability_edges.py`), the link
  allowlist (`PP_NODE_LINK_ALLOWLIST`) and the post-link symbol checks hold each binary to exactly its service set and
  keep it UI-free. Widening one is a design change, said in the pull request. The default `pp-node` has a size budget
  (`scripts/check/check_node_size.sh`).
- **Copied CMake modules.** `cmake/PpFetchPin.cmake`, `cmake/CompilerCache.cmake` and `cmake/HostCores.cmake` are
  pp-cpp-common's and pp-cpp-core's at the pin. Change them there; `check_core_cmake_copies.sh` compares.
- **Only this repository's tests.** pp-cpp-core's testing setup is on (`PP_CORE_TESTING`), its tests are off
  (`PP_CORE_BUILD_TESTS`).
- **A log is written to be sent** (pp-specs cpp-source-layout CS029, CS031). No secret or content at any level; an
  account, device or peer id goes through `LogId`, an address through `LogAddress` (pp-cpp-common's `LogText.h`).
  `check_log_text.py` (pp-cpp-common's, copied unchanged) refuses a bare one; a screen the operator reads is not a log.
- **Public repository.** Backend URLs and relay ids come into release builds from CI secrets and variables, never from
  the tree. `check_private_infra.sh` and `check_relay_ids.sh` guard this.

## Common tasks

| Task | Where to look |
|------|---------------|
| A node service (relay, mailbox, store, ledger) | `include/node/<service>/`, `src/<service>/`, `docs/services/`, [`cmake/PpNodeServices.cmake`](cmake/PpNodeServices.cmake) |
| What a node hosts for the mesh | `include/node/hosting/`, `src/hosting/`, [docs/services/hosting.md](docs/services/hosting.md) |
| The binaries' start, config, status HTTP | `src/app/node/`, [docs/CONFIGURATION.md](docs/CONFIGURATION.md) |
| Moving a pin | [`cmake/PpPins.cmake`](cmake/PpPins.cmake); whether it gets a library tag, and proofs: [`docs/RELEASE.md` § Library tags](docs/RELEASE.md#library-tags) |
| Packaging, images, the unit | `packaging/pp-node/`, `scripts/platform/`, [docs/RELEASE.md](docs/RELEASE.md) |
| A lab scenario | `tools/lab/`, [docs/TESTING.md](docs/TESTING.md) |
| A release | [docs/RELEASE.md](docs/RELEASE.md) |
