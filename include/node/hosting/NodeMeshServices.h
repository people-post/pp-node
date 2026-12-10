#pragma once

#include "mesh/types/DirectoryTypes.h"
#include "mesh/host/MeshHost.h"
#include "core/people/IdentityStore.h"
#include "core/types/MeshConfig.h"
#include "common/Error.h"

#include <functional>
#include <string>
#include <vector>
#include "node/Names.h"

/**
 * What a node hosts for the mesh (capability node; pp-node's since pp-cpp-core v3.0.0 dropped its node capability,
 * pp-dude capability-repos CR031 step 7). It reaches the mesh through MeshHost's host methods only.
 */
namespace pp::node {

/**
 * Node-role mesh services, shared by the org seed (`pp-node`) and a desktop in `MeshRole::Node`:
 * which L4 services a node hosts, how its Amp DHT / directory are configured, and the directory
 * row it publishes for itself. Callers own the MeshHost and decide when to (re)apply; policy that
 * differs by deployment (contact-aware admission on desktop, open org-seed admission) stays with
 * the caller or is named for it (`ApplyOrgSeedAdmission`).
 */

/**
 * What a node serves for `MeshHost::Start` (`MeshHostConfig::services`, pp-cpp-mesh v12): circuit relay / media relay /
 * DHT per its capabilities, and always the directory twin (N029 nd4); any other role serves none. The media relay's
 * budget, capacity and pricing ride along, and the operator's limits (`mesh.limits`, the overrides of the role's preset).
 * It sets no role: a host that serves anything must say `MeshRole::ServingNode` itself (the mesh's Start refuses a
 * Phone or Desktop that serves; pp-node's NodeBootstrap says it).
 */
void ApplyNodeHosting(mesh::MeshHostConfig& cfg, const core::MeshConfig& mesh, bool node_role);

/** DHT / directory query peers: directory rows first (N027 L1), then bootstrap seeds; deduped. */
std::vector<std::string> CollectNodeQueryPeerKeys(const std::vector<std::string>& bootstrap_peers,
                                                  const std::vector<mesh::MeshDirectoryNode>& directory_nodes = {});

/**
 * Amp DHT: participate (and publish relay records per capability) only as a node with `dht`.
 * `reach_held_down`: the reach record holds a peer down — the DHT neither dials nor keeps it
 * (pp-cpp-mesh docs/DHT.md D5); none = it never does. Nothing while Amp is down.
 */
void ConfigureNodeAmpDht(mesh::MeshHost& mesh, core::IdentityStore& identity, const core::MeshConfig& config,
                         bool node_role, std::vector<std::string> query_peer_keys,
                         std::function<bool(const std::string& peer_id)> reach_held_down = {});

/**
 * Amp directory: query `query_peer_keys`; host the directory twin only as a node. Nothing while Amp is down.
 * `choose_query_peers`: which of the keys a list asks (`MeshConnectivity::ChoosePeers`); none = every key.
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
 * This node's directory row: identity (its account's keys, `LocalDirectoryRowKeys`; none when they cannot be made),
 * capabilities, advertised (then listen, then configured) addrs, and what it runs (N032: its amp wire version and
 * `node_version`, the build's).
 */
mesh::MeshNodeHit BuildLocalMeshNodeHit(core::IdentityStore& identity, mesh::MeshHost& mesh,
                                        const core::MeshConfig& config, const std::string& node_version);

/** Org seed: admit strangers for circuit + media relay at short-term + public scope (N018). */
void ApplyOrgSeedAdmission(mesh::MeshHost& mesh);

/**
 * Org seed (`pp-node`) after the Amp stack is up: dial endpoints for the bootstrap seeds, DHT and
 * directory against them, a static self row in the directory, and open admission. In the node role it also tells
 * every peer what it runs over channel 0 (N032; `node_version` is the build's). Nothing while Amp is down.
 */
void StartOrgSeedServices(mesh::MeshHost& mesh, core::IdentityStore& identity, const core::MeshConfig& config,
                          bool node_role, const std::string& node_version);

} // namespace pp::node
