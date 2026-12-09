# node — capability docs

What a node hosts for the mesh: which L4 services it serves (circuit relay, media relay and the DHT per its
capabilities; the directory twin always), its DHT and directory config, its own directory row, and the org seed's open
admission (`ApplyNodeHosting`, `StartOrgSeedServices`, …). Every node binary links it; pp-dude's mesh in the node role
uses it too. Headless. It was pp-cpp-core's `node` capability (`pp::core`, `core/node/`) until core v3.0.0 and is
pp-node's since, on the mesh's host methods only — no `Amp()`, relay server or directory pointers (pp-dude
capability-repos CR031 step 7).

**Paths:** header [`include/node/hosting/`](../../include/node/hosting/) (`"node/hosting/…"`), sources
[`src/hosting/`](../../src/hosting/); target `pp_node_hosting` (`pp::node_hosting`). Its code is in `pp::node`. Its tests
carry the CTest label `capability:node`.

**Below it:** people, net and the base.

## Docs about it

- Contracts: [NODE_METRICS](https://github.com/people-post/pp-dude/blob/main/docs/contracts/NODE_METRICS.md); the
  directory a node serves: pp-cpp-mesh
  [MESH_DIRECTORY_AMP](https://github.com/people-post/pp-cpp-mesh/blob/main/docs/contracts/MESH_DIRECTORY_AMP.md)
- Decisions: [CR017](https://github.com/people-post/pp-dude/blob/main/projects/capability-repos/DECISIONS.md#cr017--pp-node-is-an-app-the-node-capability-is-domainnode),
  CR031 step 7 (pp-dude capability-repos)
