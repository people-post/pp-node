#include "node/hosting/NodeMeshServices.h"

#include "mesh/types/RelayScope.h"
#include "mesh/types/MediaChannel.h"
#include "mesh/dht/DhtTypes.h"
#include "mesh/discovery/AmpDirectoryProtocol.h"
#include "mesh/l4/circuit/CircuitRelayTypes.h"
#include "mesh/l4/media_relay/MediaRelayTypes.h"
#include "mesh/types/DialWorthyMultiaddrs.h"
#include "core/crypto/CryptoUtil.h"
#include "core/people/CardKeys.h"

#include <algorithm>
#include <utility>

namespace pp::node {
using namespace ::pp::core;

void ApplyNodeHosting(mesh::MeshHostConfig& cfg, const MeshConfig& mesh, bool node_role) {
  cfg.services.circuit_relay = node_role && mesh.capabilities.circuit_relay;
  cfg.services.media_relay = node_role && mesh.capabilities.media_relay;
  cfg.services.dht = node_role && mesh.capabilities.dht;
  cfg.services.directory = node_role;
  cfg.capacity = mesh.capacity;
  cfg.limits = mesh.limits;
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
  return mesh::MeshQueryPeerKeys({}, mesh::EffectiveMeshSeeds(bootstrap_peers, directory_nodes), {});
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
  cfg.local_peer_id = local_peer_id; // its records' addresses: none given, the mesh's (AdvertisedAddresses)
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
  // The account's key card: its keys typed and its KEM binding v2, as a row carries it.
  auto keys = MakeKeyCard(loaded->account_id, loaded->account_signing_public_key_b64, loaded->kem_public_key_b64,
                          [&identity](const ByteVector& bytes) { return identity.SignAccountBytes(bytes); });
  if (!keys) {
    return Error("directory row keys: " + keys.error().message);
  }
  return DirectoryRowKeys{.signing_public_key_b64 = std::move(keys->signing_public_key_b64),
                          .kem_public_key_b64 = std::move(keys->kem_public_key_b64),
                          .kem_binding_b64 = std::move(keys->kem_binding_b64)};
}

mesh::MeshOwnRow LocalMeshOwnRow(IdentityStore& identity, const MeshConfig& config, const std::string& node_version) {
  mesh::MeshOwnRow own;
  own.node_version = node_version;
  if (auto loaded = identity.Get()) {
    own.account_id = loaded->account_id; // the row's key: a node always has one
    own.nickname = loaded->nickname;
  }
  // The account's keys (the row's key is its Account ID), typed, with the binding (mesh v10 drops untyped ones).
  if (auto keys = LocalDirectoryRowKeys(identity)) {
    own.signing_public_key_b64 = std::move(keys->signing_public_key_b64);
    own.kem_public_key_b64 = std::move(keys->kem_public_key_b64);
    own.kem_binding_b64 = std::move(keys->kem_binding_b64);
  }
  own.capabilities.circuit_relay = config.capabilities.circuit_relay;
  own.capabilities.media_relay = config.capabilities.media_relay;
  own.capabilities.dht = config.capabilities.dht;
  own.capabilities.ledger_gateway = config.capabilities.ledger_gateway;
  return own;
}

mesh::MeshNodeHit BuildLocalMeshNodeHit(IdentityStore& identity, mesh::MeshHost& mesh, const MeshConfig& config,
                                        const std::string& node_version) {
  // The configured ones first, as the mesh's own rule puts the host's (MeshHost::AdvertisedAddresses), each once.
  std::vector<std::string> addresses;
  const auto add = [&addresses](std::string ma) {
    if (!ma.empty() && std::find(addresses.begin(), addresses.end(), ma) == addresses.end()) {
      addresses.push_back(std::move(ma));
    }
  };
  for (const std::string& ma : config.advertise_multiaddrs) {
    add(ma);
  }
  for (std::string& ma : mesh.AdvertisedAddresses()) {
    add(std::move(ma));
  }
  return mesh::OwnNodeHit(LocalMeshOwnRow(identity, config, node_version), mesh.LocalPeerId(),
                          mesh::DialWorthyMultiaddrs(std::move(addresses)), mesh::MeshHost::WireVersions().amp_wire);
}

mesh::MediaRelayTerms MediaRelayTermsFrom(const MeshConfig& config) {
  mesh::MediaRelayTerms terms; // the mesh's defaults: what every relay quoted before
  terms.rate = config.pricing.media_relay.rate > 0 ? config.pricing.media_relay.rate : 0.0;
  const mesh::MediaRelayBudgetConfig& budget = config.media_relay_budget;
  const auto set = [](int64_t& field, const int64_t configured) {
    if (configured > 0) {
      field = configured; // 0: the default
    }
  };
  set(terms.user_up_bps, budget.default_per_user_up_bps);
  set(terms.user_down_bps, budget.default_per_user_down_bps);
  set(terms.session_up_bps, budget.max_session_up_bps);
  set(terms.session_down_bps, budget.max_session_down_bps);
  return terms;
}

void ApplyOrgSeedAdmission(mesh::MeshHost& mesh) {
  // Strangers always: an org seed serves everyone, whatever its reachability (no contact list to rely on).
  // Each is false (nothing set) when that relay is not running: this node does not host it.
  mesh::CircuitRelayAdmissionPolicy circuit;
  circuit.strangers = mesh::RelayStrangers::Always;
  (void)mesh.SetCircuitRelayAdmission(std::move(circuit));
  mesh::MediaRelayAdmissionPolicy media;
  media.strangers = mesh::RelayStrangers::Always;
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
  // The seeds' endpoints and the query peers are the mesh's (MB001): it registered them at its start.
  ConfigureNodeAmpDht(mesh, identity, config, node_role, {});
  ConfigureNodeAmpDirectory(mesh, node_role, {});
  if (node_role) {
    mesh.SetOwnDirectoryRow(LocalMeshOwnRow(identity, config, node_version));
  }
  mesh.SetMediaRelayTerms(MediaRelayTermsFrom(config));
  ApplyOrgSeedAdmission(mesh);
}

} // namespace pp::node
