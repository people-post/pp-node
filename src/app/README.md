# src/app — pp-node

The headless node, an app of its own (capability-repos CR017, [CR028](https://github.com/people-post/pp-dude/blob/main/projects/capability-repos/DECISIONS.md#cr028--pp-node-becomes-repo-ready-in-place)): its two builds, `pp-node` and `pp-node-plus` (node-relay NR001), their tests and the node's lab tools (`pp-node-probe`, `pp-node-load`). App headers are `"app/…"`. Service headers are `"node/<service>/…"` from `include/`. It reaches the rest through the `pp_core_*` libraries it links and the pinned libraries.

- **Build:** this repo's root adds this folder when `PP_NODE_BUILD_APPS` is on, and so does pp-browser's configure from its pin; both put the binaries under `build/src/app/node/` ([BUILD](../../docs/BUILD.md)).
- **Config:** its own (`NodeConfig`, `NodeConfigLoad`), read from the same file keys with the app's rules ([CONFIGURATION § pp-node deploy overlays](../../docs/CONFIGURATION.md#pp-node-deploy-overlays)).
- **Packaging and release:** `packaging/pp-node/`, `scripts/platform/pp_node_package_linux.sh`, `.github/workflows/release.yml`.
