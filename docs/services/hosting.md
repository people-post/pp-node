# node — capability docs

What a node hosts for the mesh: which L4 services it serves (circuit relay, media relay and the DHT per its
capabilities; the directory twin always), its DHT and directory config, its own directory row, and the org seed's open
admission (`ApplyNodeHosting`, `StartOrgSeedServices`, …) and its media relay's terms from the operator's config
(`MediaRelayTermsFrom`, pushed with `MeshHost::SetMediaRelayTerms`; docs/CONFIGURATION.md § Media relay terms). Every
node binary links it; an app's mesh in the node role uses it too. Headless. It was pp-cpp-core's `node` capability (`pp::core`, `core/node/`) until core v3.0.0 and is
pp-node's since, on the mesh's host methods only — no `Amp()`, relay server or directory pointers.

**Paths:** header [`include/node/hosting/`](../../include/node/hosting/) (`"node/hosting/…"`), sources
[`src/hosting/`](../../src/hosting/); target `pp_node_hosting` (`pp::node_hosting`). Its code is in `pp::node`. Its tests
carry the CTest label `capability:node`.

**Below it:** people, net and the base.

## Docs about it

- Contracts: the directory a node serves: pp-cpp-mesh
  [MESH_DIRECTORY_AMP](https://github.com/people-post/pp-cpp-mesh/blob/main/docs/contracts/MESH_DIRECTORY_AMP.md)

## What the mesh does for it

Since pp-cpp-mesh v13.9.0 (pp-specs [mesh-node-boundary](https://github.com/people-post/pp-specs/tree/main/programs/mesh-node-boundary)
MB001–MB003), the mesh owns what this capability used to write for itself; the node only says what the mesh cannot
know.

- **Seeds and query peers (MB001).** The mesh registers the seeds' endpoints (`mesh.bootstrap_peers`) and the
  directory nodes a host pushes (`MeshHost::SetDirectoryRows`), and derives the DHT's and directory's query peers from
  them — the directory's nodes, then the seeds — re-deriving them when either changes. `ConfigureNodeAmpDht` and
  `ConfigureNodeAmpDirectory` given no keys use the mesh's; the org seed gives none. `CollectNodeQueryPeerKeys` is a
  deprecated forwarder onto the mesh's derivation for one library release.
- **The node's own row (MB002).** `LocalMeshOwnRow` says what the node is (its account and keys, its services, its
  version); `MeshHost::SetOwnDirectoryRow` serves it, with the PeerId, the wire version and the host's addresses at
  each request (`MeshHost::AdvertisedAddresses`: `mesh.advertise_multiaddrs` first, then the usable observed ones,
  dial-worthy, never a wildcard bind). Since pp-cpp-mesh v13.10.0 the DHT's records list the same addresses, read at
  each publish (before, the usable observed ones only). `BuildLocalMeshNodeHit` is a deprecated forwarder for one
  library release.
- **Protocols (MB003).** Each node service advertises the protocols it serves through a registration it holds while
  it serves (`MeshHost::AdvertiseProtocols`): the ledger role's and the relay's sit side by side, and neither
  withdraws the other's.

What changed for an operator with it: the row lists the configured addresses first (they came after the observed ones
before), is current at each request (it was fixed at start, so an address found later by UPnP or dial-back was not in
it), and never lists a wildcard bind (the old fallback could). The DHT's records now carry the configured addresses
too, first, and drop a LAN address beside a public one, as the row does.

## The media relay's data track

Since pp-cpp-mesh v13.2.0 (pp-specs traffic-classes TC009, [contracts/media](https://github.com/people-post/pp-specs/tree/main/contracts/media)),
the media relay carries a live session's data channels for a participant whose quote asks (`data: true`), and answers
their repairs from a window per seat: the mesh's defaults, 3 s and 256 KiB (`MeshHostConfig::media_relay_data`; no node
setting yet). Repairs show as `pp_media_relay_data_repairs_total{result="answered"|"asked"|"missed"}`, on the
dashboard's Relays row (Media relay frames).
