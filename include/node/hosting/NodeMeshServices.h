#pragma once

#include "mesh/types/DirectoryTypes.h"
#include "mesh/host/MeshBootstrap.h"
#include "mesh/host/MeshHost.h"
#include "core/people/IdentityStore.h"
#include "core/types/MeshConfig.h"
#include "common/Error.h"

#include <functional>
#include <string>
#include <vector>
#include "node/Names.h"

/**
 * What a node hosts for the mesh (capability node; pp-node's since pp-cpp-core v3.0.0 dropped its node capability).
 * It reaches the mesh through MeshHost's host methods only.
 */
namespace pp::node {

/**
 * Node-role mesh services, shared by the org seed (`pp-node`) and an app's mesh in `MeshRole::Node`:
 * which L4 services a node hosts, how its Amp DHT / directory are configured, and what it says of
 * itself in its directory row. The mesh owns the rest (pp-specs mesh-node-boundary MB001, MB002): the
 * seeds' endpoints, the query peers (the directory's nodes, then the seeds, kept current), the
 * advertised addresses and the row's assembly. Callers own the MeshHost and decide when to (re)apply;
 * policy that differs by deployment (contact-aware admission on an app, open org-seed admission)
 * stays with the caller or is named for it (`ApplyOrgSeedAdmission`).
 */

/**
 * What a node serves for `MeshHost::Start` (`MeshHostConfig::services`, pp-cpp-mesh v12): circuit relay / media relay /
 * DHT per its capabilities, and always the directory twin; any other role serves none. The media relay's
 * budget, capacity and pricing ride along, and the operator's limits (`mesh.limits`, the overrides of the role's preset).
 * It sets no role: a host that serves anything must say `MeshRole::ServingNode` itself (the mesh's Start refuses a
 * Phone or Desktop that serves; pp-node's NodeBootstrap says it).
 */
void ApplyNodeHosting(mesh::MeshHostConfig& cfg, const core::MeshConfig& mesh, bool node_role);

/**
 * Deprecated (lib-v2.8; goes at the next library major): the mesh derives its query peers itself and keeps them current
 * (MeshHost::QueryPeerKeys; pass no keys to ConfigureNodeAmpDht / ConfigureNodeAmpDirectory). This forwards to the
 * mesh's derivation (MeshQueryPeerKeys of EffectiveMeshSeeds): the directory's nodes that list an address to dial
 * them at, then the configured seeds' PeerIds (ADP multiaddrs only); each once.
 */
[[deprecated("the mesh derives its query peers: MeshHost::QueryPeerKeys")]]
std::vector<std::string> CollectNodeQueryPeerKeys(const std::vector<std::string>& bootstrap_peers,
                                                  const std::vector<mesh::MeshDirectoryNode>& directory_nodes = {});

/**
 * Amp DHT: participate (and publish relay records per capability, at the host's AdvertisedAddresses)
 * only as a node with `dht`. `query_peer_keys`: none = the mesh's own (MeshHost::QueryPeerKeys: the
 * directory's nodes, then the seeds), kept current as they change; given = those, as they are.
 * `reach_held_down`: the reach record holds a peer down — the DHT neither dials nor keeps it
 * (pp-cpp-mesh docs/DHT.md D5); none = it never does. Nothing while Amp is down.
 */
void ConfigureNodeAmpDht(mesh::MeshHost& mesh, core::IdentityStore& identity, const core::MeshConfig& config,
                         bool node_role, std::vector<std::string> query_peer_keys,
                         std::function<bool(const std::string& peer_id)> reach_held_down = {});

/**
 * Amp directory: query `query_peer_keys` (none = the mesh's own, kept current, as for the DHT); host the directory
 * twin only as a node. Nothing while Amp is down. `choose_query_peers`: which of the keys a list asks
 * (`MeshConnectivity::ChoosePeers`); none = every key.
 */
void ConfigureNodeAmpDirectory(
    mesh::MeshHost& mesh, bool node_role, std::vector<std::string> query_peer_keys,
    std::function<std::vector<std::string>(const std::vector<std::string>&)> choose_query_peers = {});

/**
 * The account's keys as a directory row carries them (a key card's, pp-cpp-mesh docs/DIRECTORY.md): the account's
 * signing and KEM public keys as typed blobs, and the KEM binding v2 blob the account signs (base64 each).
 */
struct DirectoryRowKeys {
  std::string signing_public_key_b64;
  std::string kem_public_key_b64;
  std::string kem_binding_b64;
};

/** This identity's row keys; an error when its account keys are not set or do not decode. */
Roe<DirectoryRowKeys> LocalDirectoryRowKeys(core::IdentityStore& identity);

/**
 * What this node says of itself in its directory row (pp-specs mesh-node-boundary MB002), for
 * MeshHost::SetOwnDirectoryRow: its account and nickname, its account's keys (`LocalDirectoryRowKeys`; none when they
 * cannot be made), its capabilities and `node_version` (the build's). The mesh adds the PeerId, the addresses
 * (MeshHost::AdvertisedAddresses), the wire version and the kind.
 */
mesh::MeshOwnRow LocalMeshOwnRow(core::IdentityStore& identity, const core::MeshConfig& config,
                                 const std::string& node_version);

/**
 * Deprecated (lib-v2.8; goes at the next library major): MeshHost::SetOwnDirectoryRow(LocalMeshOwnRow(…)) serves the
 * row, and MeshHost::OwnDirectoryRow reads it. This builds it the mesh's way (OwnNodeHit): `config.advertise_multiaddrs`
 * first, then the host's AdvertisedAddresses, dial-worthy; never a wildcard bind.
 */
[[deprecated("the mesh serves the row: MeshHost::SetOwnDirectoryRow(LocalMeshOwnRow(...))")]]
mesh::MeshNodeHit BuildLocalMeshNodeHit(core::IdentityStore& identity, mesh::MeshHost& mesh,
                                        const core::MeshConfig& config, const std::string& node_version);

/** Org seed: its circuit and media relays serve strangers always, whatever its reachability (RelayStrangers::Always). */
void ApplyOrgSeedAdmission(mesh::MeshHost& mesh);

/**
 * The media relay's terms from the operator's config (pp-specs mesh-node-boundary MB005), for
 * MeshHost::SetMediaRelayTerms: `mesh.pricing.media_relay.rate` (0 or less: free; the quote's label follows it,
 * "volunteer" at 0, else "paid"; the config's `mode` is not read), and from `mesh.media_relay_budget` the per-user
 * (`default_per_user_*_bps`) and per-session (`max_session_*_bps`) bandwidth the quotes state. Anything unset or 0 keeps
 * the mesh's default; `node_capacity_*_bps` is not read.
 */
mesh::MediaRelayTerms MediaRelayTermsFrom(const core::MeshConfig& config);

/**
 * Org seed (`pp-node`) after the Amp stack is up: the DHT and directory on the mesh's query peers (the seeds and the
 * directory's nodes, which the mesh registers and keeps current), its own row in the directory (LocalMeshOwnRow, its
 * addresses current at each request), and open admission. In the node role it also tells every peer what it runs over
 * channel 0 (`node_version` is the build's). Nothing while Amp is down.
 */
void StartOrgSeedServices(mesh::MeshHost& mesh, core::IdentityStore& identity, const core::MeshConfig& config,
                          bool node_role, const std::string& node_version);

} // namespace pp::node
