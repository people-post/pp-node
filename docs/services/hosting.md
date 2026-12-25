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

- **Seeds and query peers (MB001).** The mesh registers the seeds' endpoints (the node's helpers, `node.helpers`) and the
  directory nodes a host pushes (`MeshHost::SetDirectoryRows`), and derives the DHT's and directory's query peers from
  them, re-deriving them when either changes. Since pp-cpp-mesh v14.5.0 a row is asked only for what it offers: DHT
  questions go to the configured seeds and the rows offering `dht`, directory questions to the configured seeds, and
  parking to the configured seeds and the rows offering `circuit_relay`. A peer that answers that it does not serve a
  protocol is not asked again for a minute, doubling to 30, until its row changes what it offers. `ConfigureNodeAmpDht` and
  `ConfigureNodeAmpDirectory` given no list (unset) use the mesh's own (the org seed gives none); a node gives its
  helpers' keys as a set list (`StartOrgSeedServices`' `query_peer_keys`), so it asks no node it did not name, and an
  empty list asks nobody, not even when it has no helpers (projects/home-node HN009; pp-cpp-mesh v16.0.0, where one
  optional list replaced v14.6.0's list and `derive_query_peers_when_empty`). (`CollectNodeQueryPeerKeys`, a
  forwarder onto the mesh's derivation, went in lib-v3.0.0.)
- **The node's own row (MB002).** `LocalMeshOwnRow` says what the node is (its account and keys, its services, its
  version); `MeshHost::SetOwnDirectoryRow` serves it, with the PeerId, the wire version and the host's addresses at
  each request (`MeshHost::AdvertisedAddresses`: `mesh.advertise_multiaddrs` first, then the usable observed ones,
  dial-worthy, never a wildcard bind). Since pp-cpp-mesh v13.10.0 the DHT's records list the same addresses, read at
  each publish (before, the usable observed ones only). (`BuildLocalMeshNodeHit`, which built the row the mesh's way,
  went in lib-v3.0.0.)
- **Protocols (MB003).** Each node service advertises the protocols it serves through a registration it holds while
  it serves (`MeshHost::AdvertiseProtocols`): the ledger role's and the relay's sit side by side, and neither
  withdraws the other's.
- **Reach (pp-cpp-mesh home-reach HR001–HR005; home-node hn5).** The node climbs the mesh's ladder on the mesh's
  schedule (every 30 min, sooner to renew a mapping, on network changes): reached at its own address (direct), else
  its port mapped on the router (PCP, NAT-PMP, UPnP-IGD; deleted on stop), else parked on two public nodes from its
  seeds (relayed), else unreachable with a reason. A server reached at its public address maps nothing. A relayed node
  names its relays in its directory row, its DHT record, its claim code and its link. While relayed, its media relay
  takes no new sessions (home-node HN007: call media would cross the public node twice; `pp_node_capability{service=
  "media_relay"}` reads 0); reached directly again, it serves as configured. The home page and `/status` say it in
  the owner's words (home-node HN008): `/status`'s `reach` has `answer` (`direct`, covering the direct and mapped
  paths; `public_node`; `not_reachable`; `checking`), `text`, and short of direct a one-sentence `reason` and one thing
  to `try`, beside the mesh's own keys (`path`, `reason`, `relays`).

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
