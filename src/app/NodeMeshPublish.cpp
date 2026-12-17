#include "app/NodeMeshPublish.h"
#include "app/NodeEnvOverlay.h"
#include "core/product/DevTools.h"

#include "mesh/host/MeshHost.h"
#include "mesh/types/MeshHopDial.h"
#include "core/product/AppVersion.h"

#include "core/net/RegistrationClient.h"
#include "core/net/OrgBackendClientsImpl.h"

#include <iostream>
#include <utility>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

MeshListing MeshListingFor(const std::vector<std::string>& configured, const std::vector<std::string>& advertised,
                           std::vector<std::string> relays) {
  MeshListing listing;
  if (!configured.empty()) {
    listing.multiaddrs = configured;
  } else {
    for (const std::string& multiaddr : advertised) {
      if (mesh::MultiaddrHasPublicDialHost(multiaddr)) {
        listing.multiaddrs.push_back(multiaddr);
      }
    }
  }
  listing.relays = std::move(relays);
  return listing;
}

RegistrationPublishOpts MeshNodePublishOpts(const NodeConfig& config, const MeshListing& listing) {
  RegistrationPublishOpts publish;
  publish.entity_kind = "mesh_node";
  publish.has_capabilities = true;
  // Reached only through relays, it serves nothing for others: it claims no capability.
  if (!listing.multiaddrs.empty()) {
    publish.capabilities.circuit_relay = config.mesh.capabilities.circuit_relay;
    publish.capabilities.media_relay = config.mesh.capabilities.media_relay;
    publish.capabilities.dht = config.mesh.capabilities.dht;
    publish.capabilities.ledger_gateway = config.mesh.capabilities.ledger_gateway;
  }
  publish.amp_wire = mesh::MeshHost::WireVersions().amp_wire;
  publish.node_version = AppVersionString();
  publish.relays = listing.relays;
  return publish;
}

Roe<bool> PublishOrRenewMeshNodeListing(const NodeConfig& config, IdentityStore& identity, const std::string& nickname,
                                        const MeshListing& listing, std::shared_ptr<IRelayAudience> audience) {
  if (!config.mesh.mesh_publish || listing.Empty()) {
    return false;
  }
  if (config.registration.base_url.empty()) {
    return Error("mesh_publish requires registration.base_url");
  }
  if (const std::string problem = NodeRegistrationIdProblem(config.registration, kDeveloperRelaysAllowed);
      !problem.empty()) {
    return Error(problem); // refused before anything is asked or signed
  }

  HttpRegistrationClient registration(config.registration.base_url);
  registration.SetAudience(std::move(audience));
  const RegistrationPublishOpts publish = MeshNodePublishOpts(config, listing);

  std::string nick = nickname;
  if (nick.empty()) {
    auto loaded = identity.Get();
    if (loaded && !loaded->nickname.empty()) {
      nick = loaded->nickname;
    } else {
      nick = "pp-node";
    }
  }

  auto persisted = FinishAndPersistRegistration(registration, identity, nick, listing.multiaddrs, publish);
  if (!persisted) {
    return persisted.error();
  }
  std::cerr << "pp-node: mesh directory publish ok account=" << persisted->account_id << " peer=" << persisted->peer_id
            << " expires=" << persisted->registration_expires_at << " addresses=" << listing.multiaddrs.size()
            << " relays=" << listing.relays.size() << "\n";
  return true;
}

} // namespace pp::node
