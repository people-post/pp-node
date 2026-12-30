#pragma once

#include "mesh/dht/DhtTypes.h"
#include "mesh/host/MeshBootstrap.h"
#include "mesh/host/MeshHost.h"
#include "mesh/l4/media_relay/MediaRelayTypes.h"
#include "mesh/l4/shared/RelayAdmission.h"
#include "mesh/reach/PeerReachRecord.h"
#include "core/people/IdentityStore.h"
#include "core/product/MeshConfig.h"
#include "common/Error.h"

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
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
 * Walking in the DHT for askers that ask it to (pp-cpp-mesh docs/DHT.md § 8.2, § 8.3). Off unless the caller sets it:
 * a caller that passes nothing configures the DHT as before. Only a node that takes part helps.
 */
struct NodeDhtHelp {
  /** Walk for askers, within `limits`. Ignored unless the node takes part (`dht`). */
  bool help = false;
  /** The helper's limits on those walks; unset fields keep the mesh's starting values. */
  mesh::DhtHelpLimits limits{};
  /**
   * Which askers are known (they use the whole of the limits; strangers share the strangers' pool). Called on the
   * mesh's worker for each helped ask that would start a walk: must not block. Unset: every asker is a stranger.
   */
  std::function<mesh::DhtHelpPriority(const std::string& asker)> priority;
};

/**
 * The reach record the DHT reads (pp-cpp-mesh docs/DHT.md § 4.2, Liveness): `facts`, a peer's facts as
 * `MeshConnectivity::ReachFacts` gives them. The DHT passes over a peer held down at the addresses it failed at, asks a
 * peer that moved where a hint or a held record names it, and lets an entry go once gone (a second failure in a row a
 * minute after the first); a query peer is never held down. Unset: nobody is held down.
 */
struct NodeDhtReach {
  std::function<mesh::PeerReachFacts(const std::string& peer_id)> facts;
};

/**
 * The askers a node knows (pp-cpp-mesh docs/DHT.md § 8.3), by PeerId: replaced whole as they change, read by
 * `Priority` from the DHT's worker without waiting on a rebuild. Empty: every asker is a stranger.
 */
class NodeKnownAskers {
public:
  void Set(std::vector<std::string> peer_ids);
  mesh::DhtHelpPriority Priority(const std::string& asker) const;
  size_t Count() const;

private:
  mutable std::mutex mu_; // guards the pointer only: a read copies it, Set swaps it
  std::shared_ptr<const std::unordered_set<std::string>> peer_ids_ =
      std::make_shared<const std::unordered_set<std::string>>();
};

/**
 * Whom the media relay serves beyond its contacts, as the operator says (`mesh.media_relay_strangers`): `always` (unset)
 * or `never`; none for any other text. Its `never` serves only contacts: a node's are the devices of the relay's owner
 * and members whose registrations hold (NodeMediaRelayMembers), and the mesh adds the people in a call it carries.
 */
std::optional<mesh::RelayStrangers> ParseMediaRelayStrangers(const std::string& text);

/**
 * The media relay's members under `never` (pp-cpp-mesh MediaRelayAdmissionPolicy: contacts = the devices of the relay's
 * owner and members whose registrations hold, strangers Never), as the host reads them: each read gives the policy to
 * push when the set changed. A read that failed keeps the set in place: it neither empties it nor opens the relay to
 * strangers. Until the first read, there is no set to admit by, so the relay takes no new work (`Ready`). Under `always`
 * there is nothing to push and it is always ready: strangers are served, as without this.
 */
class NodeMediaRelayMembers {
public:
  explicit NodeMediaRelayMembers(mesh::RelayStrangers strangers = mesh::RelayStrangers::Always);

  mesh::RelayStrangers Strangers() const { return strangers_; }
  /**
   * The policy to push after a read: `held` the devices read now (none: the read failed). None when nothing is to
   * change: under `always`, after a failed read, or for the set in place. Call Pushed once the mesh took it.
   */
  std::optional<mesh::MediaRelayAdmissionPolicy> Next(const std::optional<std::vector<std::string>>& held) const;
  /** The mesh took `policy` (one Next gave): the set in place from now. */
  void Pushed(const mesh::MediaRelayAdmissionPolicy& policy);
  /** Whether the media relay may take new work: under `always`, yes; under `never`, once a set is in place. */
  bool Ready() const;
  /** How many devices the set in place names; none before the first. */
  std::optional<size_t> Count() const;

private:
  mesh::RelayStrangers strangers_;
  std::optional<std::unordered_set<std::string>> in_place_;
};

/**
 * Reads the members with `read` and pushes them to `mesh`'s media relay when they changed (NodeMediaRelayMembers):
 * whether the relay became ready by it (a first set in place), so the caller turns its serving on now. The policy is in
 * place before the relay takes new work, since the caller turns it on only after this.
 */
bool PushMediaRelayMembers(mesh::MeshHost& mesh, NodeMediaRelayMembers& members,
                           const std::optional<std::vector<std::string>>& held);

/**
 * Amp DHT: participate (and publish relay records per capability, at the host's AdvertisedAddresses)
 * only as a node with `dht`. `query_peer_keys`: unset = the mesh's own (MeshHost::QueryPeerKeys: the
 * directory's nodes, then the seeds), kept current as they change; set = exactly those, as they are, an empty list
 * asking nobody (pp-cpp-mesh v16; a braced `{}` argument is unset). `reach_held_down`: the reach record holds a peer
 * down — the DHT neither dials nor keeps it (pp-cpp-mesh docs/DHT.md D5); none = it never does. `help`: walking for
 * askers (NodeDhtHelp), off by default. Nothing while Amp is down. The self record is signed by the host's device
 * signer (MeshIdentityConfig::device_signer, pp-cpp-mesh v16.1.0); `identity` is no longer read, and goes at this
 * library's next major.
 */
void ConfigureNodeAmpDht(mesh::MeshHost& mesh, core::IdentityStore& identity, const core::MeshConfig& config,
                         bool node_role, std::optional<std::vector<std::string>> query_peer_keys,
                         std::function<bool(const std::string& peer_id)> reach_held_down = {}, NodeDhtHelp help = {});

/**
 * Amp directory: query `query_peer_keys` (unset = the mesh's own, kept current; set = exactly those, empty asking
 * nobody: as for the DHT); host the directory twin only as a node. Nothing while Amp is down. `choose_query_peers`:
 * which of the keys a list asks (`MeshConnectivity::ChoosePeers`); none = every key.
 */
void ConfigureNodeAmpDirectory(
    mesh::MeshHost& mesh, bool node_role, std::optional<std::vector<std::string>> query_peer_keys,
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
 * Org seed: its circuit relay serves strangers always, whatever its reachability (RelayStrangers::Always), and its media
 * relay as `media_strangers` says. Under `Never` the media relay takes no new work from here, admitting only contacts
 * (none yet), until the host pushes the members (PushMediaRelayMembers) and turns its serving on: no stranger is served
 * on the mesh's default, and no member is refused on an empty set.
 */
void ApplyOrgSeedAdmission(mesh::MeshHost& mesh, mesh::RelayStrangers media_strangers = mesh::RelayStrangers::Always);

/**
 * The media relay's terms from the operator's config (pp-specs mesh-node-boundary MB005), for
 * MeshHost::SetMediaRelayTerms: `mesh.pricing.media_relay.rate` (0 or less: free; the quote's label follows it,
 * "volunteer" at 0, else "paid"; the config's `mode` is not read), and from `mesh.media_relay_budget` the per-user
 * (`default_per_user_*_bps`) and per-session (`max_session_*_bps`) bandwidth the quotes state. Anything unset or 0 keeps
 * the mesh's default; `node_capacity_*_bps` is not read.
 */
mesh::MediaRelayTerms MediaRelayTermsFrom(const core::MeshConfig& config);

/**
 * Org seed (`pp-node`) after the Amp stack is up: the DHT and directory on their query peers, its own row in the
 * directory (LocalMeshOwnRow, its addresses current at each request), and its admission (ApplyOrgSeedAdmission). In the node role it also
 * tells every peer what it runs over channel 0 (`node_version` is the build's). `query_peer_keys`: none, the mesh's
 * own (the seeds, and the directory's nodes for what they offer, kept current); given, exactly those, an empty list
 * asking nobody (a node asks only its helpers, projects/home-node HN009). `help`: walking in the DHT for askers
 * (NodeDhtHelp), off by default. `reach`: the reach record its DHT reads (NodeDhtReach); unset, nobody is held down.
 * `media_strangers`: whom its media relay serves beyond its contacts (ApplyOrgSeedAdmission). Nothing while Amp is down.
 */
void StartOrgSeedServices(mesh::MeshHost& mesh, core::IdentityStore& identity, const core::MeshConfig& config,
                          bool node_role, const std::string& node_version,
                          std::optional<std::vector<std::string>> query_peer_keys = std::nullopt, NodeDhtHelp help = {},
                          NodeDhtReach reach = {}, mesh::RelayStrangers media_strangers = mesh::RelayStrangers::Always);

} // namespace pp::node
