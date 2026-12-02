# pp-node

The headless node of the [People Post](https://github.com/people-post) mesh: seeds, parking, circuits and media relay,
the DHT, a pp-ledger role when asked, and — in **pp-node-plus** — the add-on services (the message relay first).
It left [pp-dude](https://github.com/people-post/pp-dude) with its history
([capability-repos CR027, CR028](https://github.com/people-post/pp-dude/blob/main/projects/capability-repos/DECISIONS.md)).

| Path | What |
|------|------|
| [`apps/node/`](apps/node/) | The app: `pp-node`, `pp-node-plus` (one sources set, two service sets), their tests and lab tools (probes, load) |
| [`capabilities/relay/`](capabilities/relay/) | The message relay, pp-node-plus's add-on ([projects/node-relay](projects/node-relay/)) |
| [`capabilities/ledger/`](capabilities/ledger/) | The ledger role: a pp-ledger relay or miner on the node's mesh |
| [`packaging/pp-node/`](packaging/pp-node/) | The image, systemd unit, monitoring, the DHT / hard / relay labs |
| [`docs/`](docs/) | [Build](docs/BUILD.md), [configuration](docs/CONFIGURATION.md), [releases](docs/RELEASE.md), [tests](docs/TESTING.md) |
| [`scripts/`](scripts/) | Packaging (`platform/pp_node_package_linux.sh`), the node smokes (`test/pp_node_*`), checks |

The capabilities it builds on — base, product, people, net, node — are
[pp-cpp-core](https://github.com/people-post/pp-cpp-core)'s, at the tag [`cmake/PpPins.cmake`](cmake/PpPins.cmake) pins
with the other people-post libraries. A node's services are chosen at compile time
([`cmake/PpNodeServices.cmake`](cmake/PpNodeServices.cmake)): the presets `node` (`ledger`) and `plus` (`ledger`,
`relay`), or any set.

## Build

Linux and macOS, CMake 3.24+, a C++20 compiler:

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target pp-node pp-node-plus
ctest --test-dir build
```

The binaries are under `build/src/app/node`. `-DPP_CPP_CORE_SOURCE_DIR=<checkout>` (or `-DPP_SIBLINGS_DIR=..`) builds
with a local pp-cpp-core or library. A packaged build and its image: `scripts/platform/pp_node_package_linux.sh all`.
On Windows, `-DPP_NODE_BUILD_APPS=OFF` builds the capabilities (relay, mailbox, ledger) and their tests only, as
pp-dude builds them there.

pp-browser pins this repo and builds pp-node from it (its app lab runs pp-node beside the app).

## Contributing

CI runs the capability gate, clang-format 23.1.5, the relay id and private-infra checks, the build and every test on
Linux and macOS (on Windows, the capabilities and their tests), and both editions packaged with their images. CODEOWNERS: Hongwei, Kenneth, Leo.
