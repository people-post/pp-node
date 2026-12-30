# pp-node

The headless node of the [People Post](https://github.com/people-post) mesh: seeds, parking, circuits and media relay,
the DHT, a pp-ledger role when asked, and — in **pp-node-plus** — the add-on services (the message relay first).
It is also a library (`lib-v*` tags) an app pins to help the mesh.

| Path | What |
|------|------|
| [`src/app/`](src/app/) | The app: `pp-node`, `pp-node-plus` (one sources set, two service sets), their tests and lab tools (probes, load) |
| [`include/node/`](include/node/) + [`src/`](src/) | What a node hosts for the mesh (`hosting`, capability `node`) and the services: `relay` (pp-node-plus), `mailbox`, `ledger` (a pp-ledger role). Headers are `"node/<folder>/…"` |
| [`packaging/pp-node/`](packaging/pp-node/) | The image, systemd unit, monitoring, the DHT / hard / relay labs |
| [`docs/`](docs/) | [Build](docs/BUILD.md), [configuration](docs/CONFIGURATION.md), [releases](docs/RELEASE.md), [tests](docs/TESTING.md), [metrics](docs/METRICS.md), [stress lab](docs/STRESS_LAB.md), [as a child process](docs/CHILD.md) |
| [`scripts/`](scripts/) | Packaging (`platform/pp_node_package_linux.sh`), the node smokes (`test/pp_node_*`), checks |

The capabilities it builds on — base, product, people, net — are
[pp-cpp-core](https://github.com/people-post/pp-cpp-core)'s, at the tag [`cmake/PpPins.cmake`](cmake/PpPins.cmake) pins
with the other people-post libraries. The `node` capability (what a node hosts) is this repo's since core v3.0.0, and
the mesh and Amp are added here ([`cmake/PpCppMesh.cmake`](cmake/PpCppMesh.cmake),
[`cmake/PpCppAmp.cmake`](cmake/PpCppAmp.cmake)). A node's services are chosen at compile time
([`cmake/PpNodeServices.cmake`](cmake/PpNodeServices.cmake)): the presets `node` (`ledger`) and `plus` (`ledger`,
`relay`, `mailbox`), or any set.

## Build

Linux and macOS, CMake 3.24+, a C++20 compiler:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target pp-node pp-node-plus
ctest --test-dir build
```

The binaries are under `build/src/app/node`. `-DPP_CPP_CORE_SOURCE_DIR=<checkout>` (or `-DPP_SIBLINGS_DIR=..`) builds
with a local pp-cpp-core or library. A packaged build and its image: `scripts/platform/pp_node_package_linux.sh all`.
On Windows, `-DPP_NODE_BUILD_APPS=OFF` builds the capabilities (relay, mailbox, store, ledger) and their tests only, as
an app builds them there.

An app that pins this repo can build pp-node from it (its lab runs pp-node beside the app). Another project may add
this repository's root for its libraries alone: [docs/BUILD.md § Adding pp-node to another project](docs/BUILD.md#adding-pp-node-to-another-project).

## Contributing

Agents (and people) start with [AGENTS.md](AGENTS.md).

CI runs the capability gate, clang-format 23.1.5, the relay id and private-infra checks, the build and every test on
Linux and macOS (on Windows, the capabilities and their tests), and both editions packaged with their images. CODEOWNERS: Hongwei, Kenneth, Leo.
