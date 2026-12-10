#include "node/hosting/NodeMeshServices.h"

#include "mesh/types/RelayScope.h"
#include "mesh/types/MediaChannel.h"
#include "mesh/dht/DhtTypes.h"
#include "mesh/discovery/AmpDirectoryProtocol.h"
#include "mesh/l4/circuit/CircuitRelayTypes.h"
#include "mesh/l4/media_relay/MediaRelayTypes.h"
#include "mesh/reachability/AmpObservedAddrs.h"
#include "core/types/DialWorthyMultiaddrs.h"
#include "core/types/MultiaddrPeerId.h"
#include "core/crypto/CryptoUtil.h"
#include "core/people/CardKeys.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace pp::node {
using namespace ::pp::core;

namespace {

void RegisterSeedEndpoints(mesh::MeshHost& mesh, const std::vector<std::string>& bootstrap_peers) {
  for (const std::string& ma : bootstrap_peers) {
    const std::string peer_id = PeerIdFromMultiaddr(ma);
    if (peer_id.empty() || ma.empty()) {
      continue;
    }
    (void)mesh.RegisterEndpoint(peer_id, ma);
  }
}

} // namespace

void ApplyNodeHosting(mesh::MeshHostConfig& cfg, const MeshConfig& mesh, bool node_role) {
  cfg.services.circuit_relay = node_role && mesh.capabilities.circuit_relay;
  cfg.services.media_relay = node_role && mesh.capabilities.media_relay;
  cfg.services.dht = node_role && mesh.capabilities.dht;
  cfg.services.directory = node_role;
  cfg.media_relay_budget = mesh.media_relay_budget;
  cfg.capacity = mesh.capacity;
  cfg.limits = mesh.limits;
  cfg.media_relay_pricing = mesh.pricing.media_relay;
  cfg.media_relay_video.serve_levels.clear();
  for (const int level : mesh.media_relay_video.serve_levels) {
    if (mesh::IsVideoLevel(level)) {
      cfg.media_relay_video.serve_levels.push_back(static_cast<uint8_t>(level));
    }
  }
  cfg.media_relay_video.carry_levels = mesh.media_relay_video.carry_levels;
  cfg.media_relay_video.strict = mesh.media_relay_video.strict;
}

std::vector<std::string> CollectNodeQueryPeerKeys(const std::vector<std::string>& bootstrap_peers,
                                                  const std::vector<mesh::MeshDirectoryNode>& directory_nodes) {
  std::vector<std::string> keys;
  std::unordered_set<std::string> seen;
  for (const mesh::MeshDirectoryNode& node : directory_nodes) {
    if (node.peer_id.empty() || !seen.insert(node.peer_id).second) {
      continue;
    }
    keys.push_back(node.peer_id);
  }
  for (const std::string& ma : bootstrap_peers) {
    const std::string peer_id = PeerIdFromMultiaddr(ma);
    if (peer_id.empty() || !seen.insert(peer_id).second) {
      continue;
    }
    keys.push_back(peer_id);
  }
  return keys;
}

void ConfigureNodeAmpDht(mesh::MeshHost& mesh, IdentityStore& identity, const MeshConfig& config, bool node_role,
                         std::vector<std::string> query_peer_keys,
                         std::function<bool(const std::string& peer_id)> reach_held_down) {
  const std::string local_peer_id = mesh.LocalPeerId();
  if (local_peer_id.empty()) {
    return; // Amp is down: no DHT to configure
  }
  const bool participate = node_role && config.capabilities.dht;

  mesh::AmpDhtProtocolConfig cfg;
  cfg.local_peer_id = local_peer_id;
  cfg.listen_multiaddrs = DialWorthyMultiaddrs(mesh.AdvertisedListenMultiaddrs());
  if (cfg.listen_multiaddrs.empty() && mesh::IsUsableAdpListen(mesh.AmpListenMultiaddr())) {
    cfg.listen_multiaddrs = {mesh.AmpListenMultiaddr()};
  }
  if (auto priv = identity.GetDeviceMlDsaPrivateKey()) {
    cfg.device_signing_secret = *priv;
  }
  if (auto pub = identity.GetDeviceMlDsaPublicKey()) {
    cfg.device_signing_public = *pub;
  }
  cfg.tunables = config.dht;
  cfg.query_peer_keys = std::move(query_peer_keys);
  cfg.participate = participate;
  cfg.publish_circuit_relay = participate && config.capabilities.circuit_relay;
  cfg.publish_media_relay = participate && config.capabilities.media_relay;
  cfg.reach_held_down = std::move(reach_held_down);
  mesh.ConfigureAmpDht(std::move(cfg));
  mesh.RefreshAmpDhtHosting(participate);
}

void ConfigureNodeAmpDirectory(
    mesh::MeshHost& mesh, bool node_role, std::vector<std::string> query_peer_keys,
    std::function<std::vector<std::string>(const std::vector<std::string>&)> choose_query_peers) {
  const std::string local_peer_id = mesh.LocalPeerId();
  if (local_peer_id.empty()) {
    return; // Amp is down: no directory to configure
  }
  mesh::AmpDirectoryProtocolConfig cfg;
  cfg.local_peer_id = local_peer_id;
  cfg.query_peer_keys = std::move(query_peer_keys);
  cfg.choose_query_peers = std::move(choose_query_peers);
  mesh.ConfigureAmpDirectory(std::move(cfg));
  mesh.RefreshAmpDirectoryHosting(node_role);
}

Roe<DirectoryRowKeys> LocalDirectoryRowKeys(IdentityStore& identity) {
  auto loaded = identity.Get();
  if (!loaded) {
    return loaded.error();
  }
  if (loaded->account_signing_public_key_b64.empty() || loaded->kem_public_key_b64.empty()) {
    return Error("directory row keys: the account keys are not set");
  }
  // The account's key card: its keys typed and its KEM binding v2 (ACCOUNT_CARD § Key card), as a row carries it.
  auto keys = MakeKeyCard(loaded->account_id, loaded->account_signing_public_key_b64, loaded->kem_public_key_b64,
                          [&identity](const ByteVector& bytes) { return identity.SignAccountBytes(bytes); });
  if (!keys) {
    return Error("directory row keys: " + keys.error().message);
  }
  return DirectoryRowKeys{.signing_public_key_b64 = std::move(keys->signing_public_key_b64),
                          .kem_public_key_b64 = std::move(keys->kem_public_key_b64),
                          .kem_binding_b64 = std::move(keys->kem_binding_b64)};
}

mesh::MeshNodeHit BuildLocalMeshNodeHit(IdentityStore& identity, mesh::MeshHost& mesh, const MeshConfig& config,
                                        const std::string& node_version) {
  mesh::MeshNodeHit hit;
  hit.entity_kind = "mesh_node";
  hit.amp_wire = mesh::MeshHost::WireVersions().amp_wire;
  hit.node_version = node_version;
  if (auto loaded = identity.Get()) {
    hit.account_id = loaded->account_id; // the row's key (multi-relay MR001): a node always has one
    if (!loaded->nickname.empty()) {
      hit.nickname = loaded->nickname;
    }
  }
  // The account's keys (the row's key is its Account ID), typed, with the binding (mesh v10 drops untyped ones).
  if (auto keys = LocalDirectoryRowKeys(identity)) {
    hit.signing_public_key_b64 = std::move(keys->signing_public_key_b64);
    hit.kem_public_key_b64 = std::move(keys->kem_public_key_b64);
    hit.kem_binding_b64 = std::move(keys->kem_binding_b64);
  }
  hit.capabilities.circuit_relay = config.capabilities.circuit_relay;
  hit.capabilities.media_relay = config.capabilities.media_relay;
  hit.capabilities.dht = config.capabilities.dht;
  hit.capabilities.ledger_gateway = config.capabilities.ledger_gateway;
  mesh::DirectoryEndpoint ep;
  ep.peer_id = mesh.LocalPeerId(); // empty while Amp is down: no endpoint then
  for (const std::string& ma : mesh.AdvertisedListenMultiaddrs()) {
    if (!ma.empty()) {
      ep.multiaddrs.push_back(ma);
    }
  }
  if (ep.multiaddrs.empty() && mesh::IsUsableAdpListen(mesh.AmpListenMultiaddr())) {
    ep.multiaddrs.push_back(mesh.AmpListenMultiaddr());
  }
  for (const std::string& ma : config.advertise_multiaddrs) {
    if (!ma.empty() && std::find(ep.multiaddrs.begin(), ep.multiaddrs.end(), ma) == ep.multiaddrs.end()) {
      ep.multiaddrs.push_back(ma);
    }
  }
  // Published for readers anywhere: not the container's or the LAN's address beside a public one (#379).
  ep.multiaddrs = DialWorthyMultiaddrs(std::move(ep.multiaddrs));
  if (!ep.peer_id.empty()) {
    hit.endpoints.push_back(std::move(ep));
  }
  return hit;
}

void ApplyOrgSeedAdmission(mesh::MeshHost& mesh) {
  // Do not rely on an empty contact set to mean "serve everyone".
  const mesh::RelayScopeMask org_serve =
      mesh::kRelayScopeShortTerm | static_cast<mesh::RelayScopeMask>(mesh::RelayScope::Public);
  // Each is false (nothing set) when that relay is not running: this node does not host it.
  mesh::CircuitRelayAdmissionPolicy circuit;
  circuit.serve_scope_mask = org_serve;
  (void)mesh.SetCircuitRelayAdmission(std::move(circuit));
  mesh::MediaRelayAdmissionPolicy media;
  media.prefer_contacts_only = false;
  media.serve_scope_mask = org_serve;
  (void)mesh.SetMediaRelayAdmission(std::move(media));
}

void StartOrgSeedServices(mesh::MeshHost& mesh, IdentityStore& identity, const MeshConfig& config, const bool node_role,
                          const std::string& node_version) {
  if (mesh.LocalPeerId().empty()) {
    return; // Amp is down
  }
  if (node_role) {
    mesh.SetAdvertisedNodeInfo(node_version, {});
  }
  RegisterSeedEndpoints(mesh, config.bootstrap_peers);
  ConfigureNodeAmpDht(mesh, identity, config, node_role, CollectNodeQueryPeerKeys(config.bootstrap_peers));
  ConfigureNodeAmpDirectory(mesh, node_role, CollectNodeQueryPeerKeys(config.bootstrap_peers));
  if (node_role) {
    // False when the directory is not running (the mesh hosts it whenever Amp is up).
    (void)mesh.SetDirectoryNodes({BuildLocalMeshNodeHit(identity, mesh, config, node_version)});
  }
  ApplyOrgSeedAdmission(mesh);
}

} // namespace pp::node
