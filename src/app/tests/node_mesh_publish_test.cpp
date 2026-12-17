#include "app/NodeMeshPublish.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>
#include <vector>

namespace pp::node {
namespace {

const std::string kRelay = "QmXsqpSGJBw3c6nzQT4oiftb7ucmEr93tfi3QsjRLPDzjR"; // a PeerId

TEST(NodeMeshPublishTest, TheConfiguredAddressesAreListedAsTheOperatorWroteThem) {
  const MeshListing listing =
      MeshListingFor({"/dns4/node.example/udp/8622/adp/2"},
                     {"/ip4/198.51.100.4/udp/8622/adp/2", "/ip4/192.168.1.5/udp/8622/adp/2"}, {});
  EXPECT_EQ(listing.multiaddrs, std::vector<std::string>{"/dns4/node.example/udp/8622/adp/2"});
  EXPECT_TRUE(listing.relays.empty());
}

TEST(NodeMeshPublishTest, WithoutConfiguredAddressesOnlyThePublicAdvertisedOnesAreListed) {
  const MeshListing listing = MeshListingFor({},
                                             {"/ip4/192.168.1.5/udp/8622/adp/2", "/ip4/198.51.100.4/udp/40001/adp/2",
                                              "/ip4/127.0.0.1/udp/8622/adp/2", "/ip6/fe80::1/udp/8622/adp/2"},
                                             {kRelay});
  EXPECT_EQ(listing.multiaddrs, std::vector<std::string>{"/ip4/198.51.100.4/udp/40001/adp/2"});
  EXPECT_EQ(listing.relays, std::vector<std::string>{kRelay});
  EXPECT_FALSE(listing.Empty());
}

TEST(NodeMeshPublishTest, APrivateAddressAndNoRelayIsAnEmptyListing) {
  EXPECT_TRUE(MeshListingFor({}, {"/ip4/192.168.1.5/udp/8622/adp/2"}, {}).Empty());
}

TEST(NodeMeshPublishTest, ANodeWithAnAddressClaimsWhatItRunsAndSendsItsRelaysEvenWhenNone) {
  NodeConfig config;
  config.mesh.capabilities.circuit_relay = true;
  config.mesh.capabilities.dht = true;
  const RegistrationPublishOpts publish =
      MeshNodePublishOpts(config, MeshListingFor({}, {"/ip4/198.51.100.4/udp/8622/adp/2"}, {}));
  EXPECT_EQ(publish.entity_kind, "mesh_node");
  EXPECT_TRUE(publish.has_capabilities);
  EXPECT_TRUE(publish.capabilities.circuit_relay);
  EXPECT_TRUE(publish.capabilities.dht);
  ASSERT_TRUE(publish.relays.has_value()); // `[]`: the directory drops relays the node no longer has
  EXPECT_TRUE(publish.relays->empty());
}

TEST(NodeMeshPublishTest, ANodeReachedOnlyThroughRelaysClaimsNoCapability) {
  NodeConfig config;
  config.mesh.capabilities.circuit_relay = true;
  config.mesh.capabilities.media_relay = true;
  config.mesh.capabilities.dht = true;
  config.mesh.capabilities.ledger_gateway = true;
  const RegistrationPublishOpts publish =
      MeshNodePublishOpts(config, MeshListingFor({}, {"/ip4/192.168.1.5/udp/8622/adp/2"}, {kRelay}));
  EXPECT_TRUE(publish.has_capabilities); // sent, all off
  EXPECT_FALSE(publish.capabilities.circuit_relay);
  EXPECT_FALSE(publish.capabilities.media_relay);
  EXPECT_FALSE(publish.capabilities.dht);
  EXPECT_FALSE(publish.capabilities.ledger_gateway);
  ASSERT_TRUE(publish.relays.has_value());
  EXPECT_EQ(*publish.relays, std::vector<std::string>{kRelay});
}

TEST(NodeMeshPublishTest, NothingIsAskedWhenPublishIsOffOrTheListingIsEmpty) {
  NodeConfig config;
  config.mesh.mesh_publish = false;
  config.registration.base_url = "http://127.0.0.1:9"; // never reached
  IdentityStore identity((std::filesystem::temp_directory_path() / "pp-node-mesh-publish-unread").string());
  auto off = PublishOrRenewMeshNodeListing(config, identity, "", MeshListingFor({}, {}, {kRelay}), nullptr);
  ASSERT_TRUE(off);
  EXPECT_FALSE(*off);
  config.mesh.mesh_publish = true;
  auto empty = PublishOrRenewMeshNodeListing(config, identity, "", MeshListing{}, nullptr);
  ASSERT_TRUE(empty);
  EXPECT_FALSE(*empty);
}

} // namespace
} // namespace pp::node
