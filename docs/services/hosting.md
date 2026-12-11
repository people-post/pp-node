# node — capability docs

What a node hosts for the mesh: which L4 services it serves (circuit relay, media relay and the DHT per its
capabilities; the directory twin always), its DHT and directory config, its own directory row, and the org seed's open
admission (`ApplyNodeHosting`, `StartOrgSeedServices`, …). Every node binary links it; an app's mesh in the node role
uses it too. Headless. It was pp-cpp-core's `node` capability (`pp::core`, `core/node/`) until core v3.0.0 and is
pp-node's since, on the mesh's host methods only — no `Amp()`, relay server or directory pointers.

**Paths:** header [`include/node/hosting/`](../../include/node/hosting/) (`"node/hosting/…"`), sources
[`src/hosting/`](../../src/hosting/); target `pp_node_hosting` (`pp::node_hosting`). Its code is in `pp::node`. Its tests
carry the CTest label `capability:node`.

**Below it:** people, net and the base.

## Docs about it

- Contracts: the directory a node serves: pp-cpp-mesh
  [MESH_DIRECTORY_AMP](https://github.com/people-post/pp-cpp-mesh/blob/main/docs/contracts/MESH_DIRECTORY_AMP.md)

## The media relay's data track

Since pp-cpp-mesh v13.2.0 (pp-specs traffic-classes TC009, [contracts/media](https://github.com/people-post/pp-specs/tree/main/contracts/media)),
the media relay carries a live session's data channels for a participant whose quote asks (`data: true`), and answers
their repairs from a window per seat: the mesh's defaults, 3 s and 256 KiB (`MeshHostConfig::media_relay_data`; no node
setting yet). Repairs show as `pp_media_relay_data_repairs_total{result="answered"|"asked"|"missed"}`, on the
dashboard's Relays row (Media relay frames).
