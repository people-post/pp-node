#include "node/hosting/NodeMeshServices.h"

#include "mesh/types/RelayScope.h"
#include "mesh/types/MediaChannel.h"
#include "mesh/dht/DhtTypes.h"
#include "mesh/discovery/AmpDirectoryProtocol.h"
#include "mesh/reach/PeerReachSelect.h"
#include "mesh/l4/circuit/CircuitRelayTypes.h"
#include "mesh/l4/media_relay/MediaRelayTypes.h"
#include "mesh/types/DialWorthyMultiaddrs.h"
#include "core/crypto/CryptoUtil.h"
#include "core/people/CardKeys.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace pp::node {

void NodeKnownAskers::Set(std::vector<std::string> peer_ids) {
  auto next = std::make_shared<const std::unordered_set<std::string>>(std::make_move_iterator(peer_ids.begin()),
                                                                      std::make_move_iterator(peer_ids.end()));
  const std::lock_guard<std::mutex> lock(mu_);
  peer_ids_ = std::move(next);
}

mesh::DhtHelpPriority NodeKnownAskers::Priority(const std::string& asker) const {
  std::shared_ptr<const std::unordered_set<std::string>> peer_ids;
  {
    const std::lock_guard<std::mutex> lock(mu_);
    peer_ids = peer_ids_;
  }
  return peer_ids->contains(asker) ? mesh::DhtHelpPriority::Known : mesh::DhtHelpPriority::Stranger;
}

size_t NodeKnownAskers::Count() const {
  const std::lock_guard<std::mutex> lock(mu_);
  return peer_ids_->size();
}

std::optional<mesh::RelayStrangers> ParseMediaRelayStrangers(const std::string& text) {
  if (text == "always") {
    return mesh::RelayStrangers::Always;
  }
  if (text == "never") {
    return mesh::RelayStrangers::Never;
  }
  return std::nullopt;
}

NodeMediaRelayMembers::NodeMediaRelayMembers(const mesh::RelayStrangers strangers) : strangers_(strangers) {}

std::optional<mesh::MediaRelayAdmissionPolicy> NodeMediaRelayMembers::Next(
    const std::optional<std::vector<std::string>>& held) const {
  if (strangers_ != mesh::RelayStrangers::Never || !held) {
    return std::nullopt; // always: nothing to push; a failed read: the set in place stays
  }
  std::unordered_set<std::string> next(held->begin(), held->end());
  if (in_place_ && *in_place_ == next) {
    return std::nullopt;
  }
  mesh::MediaRelayAdmissionPolicy policy;
  policy.contact_peer_ids = std::move(next);
  policy.strangers = mesh::RelayStrangers::Never;
  return policy;
}

void NodeMediaRelayMembers::Pushed(const mesh::MediaRelayAdmissionPolicy& policy) {
  in_place_ = policy.contact_peer_ids;
}

bool NodeMediaRelayMembers::Ready() const {
  return strangers_ != mesh::RelayStrangers::Never || in_place_.has_value();
}

std::optional<size_t> NodeMediaRelayMembers::Count() const {
  return in_place_ ? std::optional<size_t>(in_place_->size()) : std::nullopt;
}

bool PushMediaRelayMembers(mesh::MeshHost& mesh, NodeMediaRelayMembers& members,
                           const std::optional<std::vector<std::string>>& held) {
  auto policy = members.Next(held);
  if (!policy) {
    return false;
  }
  const bool was_ready = members.Ready();
  if (!mesh.SetMediaRelayAdmission(*policy)) {
    return false; // the media relay is not running: nothing in place, read again next time
  }
  members.Pushed(*policy);
  return !was_ready;
}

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

namespace {

/** ConfigureNodeAmpDht's work, the reach record wired by `wire_reach` (none: nobody held down). */
void ConfigureDht(mesh::MeshHost& mesh, const MeshConfig& config, const bool node_role,
                  std::optional<std::vector<std::string>> query_peer_keys,
                  const std::function<void(mesh::AmpDhtProtocolConfig&)>& wire_reach, NodeDhtHelp help) {
  const std::string local_peer_id = mesh.LocalPeerId();
  if (local_peer_id.empty()) {
    return; // Amp is down: no DHT to configure
  }
  const bool participate = node_role && config.capabilities.dht;

  mesh::AmpDhtProtocolConfig cfg;
  cfg.local_peer_id = local_peer_id; // its records' addresses: none given, the mesh's (AdvertisedAddresses)
  // The self record is signed by the host's device signer, with the host's public key (pp-cpp-mesh v16.1.0): no key
  // is given here.
  cfg.tunables = config.dht;
  cfg.query_peer_keys = std::move(query_peer_keys); // unset: the mesh derives them and keeps them current
  cfg.participate = participate;
  cfg.publish_circuit_relay = participate && config.capabilities.circuit_relay;
  cfg.publish_media_relay = participate && config.capabilities.media_relay;
  if (wire_reach) {
    wire_reach(cfg);
  }
  // Walking for askers: only a node that takes part, and only when the caller asks for it (off by default).
  cfg.help = participate && help.help;
  cfg.help_limits = help.limits;
  cfg.help_priority = std::move(help.priority);
  mesh.ConfigureAmpDht(std::move(cfg));
  mesh.RefreshAmpDhtHosting(participate);
}

} // namespace

void ConfigureNodeAmpDht(mesh::MeshHost& mesh, IdentityStore& /*identity*/, const MeshConfig& config, bool node_role,
                         std::optional<std::vector<std::string>> query_peer_keys,
                         std::function<bool(const std::string& peer_id)> reach_held_down, NodeDhtHelp help) {
  ConfigureDht(
      mesh, config, node_role, std::move(query_peer_keys),
      [&reach_held_down](mesh::AmpDhtProtocolConfig& cfg) { cfg.reach_held_down = std::move(reach_held_down); },
      std::move(help));
}

void ConfigureNodeAmpDirectory(
    mesh::MeshHost& mesh, bool node_role, std::optional<std::vector<std::string>> query_peer_keys,
    std::function<std::vector<std::string>(const std::vector<std::string>&)> choose_query_peers) {
  const std::string local_peer_id = mesh.LocalPeerId();
  if (local_peer_id.empty()) {
    return; // Amp is down: no directory to configure
  }
  mesh::AmpDirectoryProtocolConfig cfg;
  cfg.local_peer_id = local_peer_id;
  cfg.query_peer_keys = std::move(query_peer_keys); // unset: the mesh derives them and keeps them current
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

void ApplyOrgSeedAdmission(mesh::MeshHost& mesh, const mesh::RelayStrangers media_strangers) {
  // Strangers always: an org seed serves everyone, whatever its reachability (no contact list to rely on).
  // Each is false (nothing set) when that relay is not running: this node does not host it.
  mesh::CircuitRelayAdmissionPolicy circuit;
  circuit.strangers = mesh::RelayStrangers::Always;
  (void)mesh.SetCircuitRelayAdmission(std::move(circuit));
  if (media_strangers == mesh::RelayStrangers::Never) {
    // No new work first, then the rule: the mesh's default (no rule) would serve everyone. The host turns serving on
    // once its members are in place (PushMediaRelayMembers).
    (void)mesh.SetMediaRelayServeInbound(false);
  }
  mesh::MediaRelayAdmissionPolicy media;
  media.strangers = media_strangers;
  (void)mesh.SetMediaRelayAdmission(std::move(media));
}

void StartOrgSeedServices(mesh::MeshHost& mesh, IdentityStore& identity, const MeshConfig& config, const bool node_role,
                          const std::string& node_version, std::optional<std::vector<std::string>> query_peer_keys,
                          NodeDhtHelp help, NodeDhtReach reach, const mesh::RelayStrangers media_strangers) {
  if (mesh.LocalPeerId().empty()) {
    return; // Amp is down
  }
  // Who the relays admit first: the media relay took work from the end of Start on the mesh's default (everyone).
  ApplyOrgSeedAdmission(mesh, media_strangers);
  if (node_role) {
    mesh.SetAdvertisedNodeInfo(node_version, {});
  }
  // The seeds' endpoints are the mesh's (MB001): it registered them at its start. The query peers are the mesh's too,
  // unless the host names them.
  ConfigureDht(
      mesh, config, node_role, query_peer_keys,
      [&reach](mesh::AmpDhtProtocolConfig& cfg) {
        if (reach.facts) {
          mesh::WireDhtReach(cfg, std::move(reach.facts));
        }
      },
      std::move(help));
  ConfigureNodeAmpDirectory(mesh, node_role, std::move(query_peer_keys));
  if (node_role) {
    mesh.SetOwnDirectoryRow(LocalMeshOwnRow(identity, config, node_version));
  }
  mesh.SetMediaRelayTerms(MediaRelayTermsFrom(config));
}

} // namespace pp::node
