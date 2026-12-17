#pragma once

#include "app/NodeConfig.h"
#include "core/net/OrgBackendClients.h"
#include "core/net/RelayAudience.h"
#include "core/people/IdentityStore.h"

#include "common/Error.h"

#include <memory>
#include <string>
#include <vector>

namespace pp::node {
using namespace ::pp::core;

/** What this node lists of itself in the mesh directory: where to dial it, and the relays it is reachable through. */
struct MeshListing {
  std::vector<std::string> multiaddrs;
  std::vector<std::string> relays;

  bool operator==(const MeshListing&) const = default;
  /** Nothing to dial it at: no row is published. */
  [[nodiscard]] bool Empty() const { return multiaddrs.empty() && relays.empty(); }
};

/**
 * The listing now: the configured `advertise_multiaddrs` when there are any (the operator's word), else the public
 * entries of `advertised` (MeshHost::AdvertisedAddresses: a router mapping or an address a dial-back reached);
 * `relays` as given (MeshHost::AdvertisedRelays: the relays it is parked on while its verdict is relayed).
 */
MeshListing MeshListingFor(const std::vector<std::string>& configured, const std::vector<std::string>& advertised,
                           std::vector<std::string> relays);

/**
 * The mesh_node registration's extras for `listing`: what the node runs, and its relays, always set (so the directory
 * drops relays the node no longer has). A node with relays and no address serves nothing for others: it claims no
 * capability (home-node hn5).
 */
RegistrationPublishOpts MeshNodePublishOpts(const NodeConfig& config, const MeshListing& listing);

/**
 * Register/renew this pp-node as entity_kind=mesh_node with `listing` (MeshListingFor), signed for the relay `audience`
 * names (its expected PeerId: nothing is signed while it does not match its address or none is known).
 * False, nothing asked, when mesh_publish is off or the listing is empty; an error without registration.base_url.
 */
Roe<bool> PublishOrRenewMeshNodeListing(const NodeConfig& config, IdentityStore& identity, const std::string& nickname,
                                        const MeshListing& listing, std::shared_ptr<IRelayAudience> audience);

} // namespace pp::node
