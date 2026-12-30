#include "app/NodeOutward.h"

#include "core/product/MeshRole.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace ::pp::core;
using pp::node::ApplyNodeOutward;
using pp::node::FinishNodeOutward;
using pp::node::HelperPeerIds;
using pp::node::NodeOutward;
using pp::node::NodeOutwardAsk;
using pp::node::ReadNodeOutwardAsk;

namespace {

constexpr char kHelper[] = "/ip4/203.0.113.10/udp/443/adp/2/p2p/QmZyhSEd95N31Az5Fvr9ZJ9Ugarzy5B1pbFfuUXtxEC9Cv";
constexpr char kOther[] = "/ip4/203.0.113.20/udp/443/adp/2/p2p/Qmc1TDTb6K4ymGNKMBHG6c45kxu7qA7TtCXdDfZxupStTj";
// kOther's PeerId, reached through kHelper's node: not an address a helper can be dialled at.
constexpr char kRelayed[] =
    "/ip4/203.0.113.10/udp/443/adp/2/p2p/QmZyhSEd95N31Az5Fvr9ZJ9Ugarzy5B1pbFfuUXtxEC9Cv/"
    "p2p-circuit/p2p/Qmc1TDTb6K4ymGNKMBHG6c45kxu7qA7TtCXdDfZxupStTj";

Object NodeSection(const char* json_key, Value value) {
  Object node;
  node.set(json_key, std::move(value));
  return node;
}

Value Strings(std::vector<std::string> items) {
  auto array = std::make_shared<Array>();
  for (std::string& item : items) {
    array->elements.emplace_back(std::move(item));
  }
  return array;
}

/** What OpenPpNodeDataDir does with an ask, over a mesh config that holds the old names. */
NodeOutward Resolve(const NodeOutwardAsk& ask, MeshConfig& mesh, bool old_publish_set = false) {
  std::vector<std::string> warnings;
  auto outward = ApplyNodeOutward(ask, mesh, old_publish_set, warnings);
  EXPECT_TRUE(outward) << (outward ? "" : outward.error().message);
  NormalizeMeshConfig(mesh);
  FinishNodeOutward(*outward, mesh);
  return *outward;
}

} // namespace

TEST(NodeOutwardTest, NothingSetKeepsTheDefaultHelpersAndTodaysListedRule) {
  auto ask = ReadNodeOutwardAsk(Object{}, nullptr, nullptr);
  ASSERT_TRUE(ask);
  EXPECT_FALSE(ask->helpers);
  EXPECT_FALSE(ask->listed);

  MeshConfig mesh;
  mesh.mesh_publish = true; // today's rule already applied: configured addresses
  const NodeOutward outward = Resolve(*ask, mesh);
  EXPECT_EQ(outward.helpers_from, NodeOutward::HelpersFrom::Default);
  EXPECT_FALSE(outward.helpers.empty()) << "a production build's default list";
  EXPECT_EQ(outward.helpers, mesh.bootstrap_peers);
  EXPECT_TRUE(outward.listed);
  EXPECT_FALSE(outward.listed_set);
  EXPECT_STREQ(pp::node::HelpersFromKey(outward.helpers_from), "default");
}

TEST(NodeOutwardTest, NoneInTheEnvironmentOrAnEmptyListMeansNoHelpers) {
  for (const bool from_env : {true, false}) {
    auto ask = from_env ? ReadNodeOutwardAsk(Object{}, "none", nullptr)
                        : ReadNodeOutwardAsk(NodeSection("helpers", Strings({})), nullptr, nullptr);
    ASSERT_TRUE(ask);
    ASSERT_TRUE(ask->helpers);
    EXPECT_TRUE(ask->helpers->empty());

    MeshConfig mesh;
    const NodeOutward outward = Resolve(*ask, mesh);
    EXPECT_EQ(outward.helpers_from, NodeOutward::HelpersFrom::None);
    EXPECT_TRUE(outward.helpers.empty());
    EXPECT_TRUE(mesh.bootstrap_peers.empty()) << "the mesh's default list is cleared again";
    EXPECT_TRUE(HelperPeerIds(outward).empty());
  }
}

TEST(NodeOutwardTest, AnEmptyVariableSaysNothing) {
  auto ask = ReadNodeOutwardAsk(Object{}, "", "");
  ASSERT_TRUE(ask);
  EXPECT_FALSE(ask->helpers);
  EXPECT_FALSE(ask->listed);
}

TEST(NodeOutwardTest, HelpersSetReplaceTheOldListAndSaySo) {
  auto ask = ReadNodeOutwardAsk(Object{}, kHelper, nullptr);
  ASSERT_TRUE(ask);
  MeshConfig mesh;
  mesh.bootstrap_peers = {kOther};
  std::vector<std::string> warnings;
  auto outward = ApplyNodeOutward(*ask, mesh, false, warnings);
  ASSERT_TRUE(outward);
  ASSERT_EQ(warnings.size(), 1u);
  EXPECT_NE(warnings.front().find("PP_NODE_BOOTSTRAP_PEERS"), std::string::npos);
  FinishNodeOutward(*outward, mesh);
  EXPECT_EQ(outward->helpers_from, NodeOutward::HelpersFrom::Set);
  EXPECT_EQ(outward->helpers, std::vector<std::string>{kHelper});
  EXPECT_EQ(HelperPeerIds(*outward), std::vector<std::string>{"QmZyhSEd95N31Az5Fvr9ZJ9Ugarzy5B1pbFfuUXtxEC9Cv"});
}

TEST(NodeOutwardTest, TheOldListAloneIsHelpersSet) {
  MeshConfig mesh;
  mesh.bootstrap_peers = {kOther};
  const NodeOutward outward = Resolve(NodeOutwardAsk{}, mesh);
  EXPECT_EQ(outward.helpers_from, NodeOutward::HelpersFrom::Set);
  EXPECT_EQ(outward.helpers, std::vector<std::string>{kOther});
}

TEST(NodeOutwardTest, AHelperThatIsNotADirectAddressIsNotUsedAndSaysSo) {
  const std::string named = std::string(kHelper) + "," + kRelayed + ",/ip4/203.0.113.30/udp/443/adp/2";
  auto ask = ReadNodeOutwardAsk(Object{}, named.c_str(), nullptr);
  ASSERT_TRUE(ask);
  MeshConfig mesh;
  std::vector<std::string> warnings;
  auto outward = ApplyNodeOutward(*ask, mesh, false, warnings);
  ASSERT_TRUE(outward) << outward.error().message;
  ASSERT_EQ(warnings.size(), 1u);
  EXPECT_NE(warnings.front().find(kRelayed), std::string::npos) << warnings.front();
  EXPECT_NE(warnings.front().find("/ip4/203.0.113.30/udp/443/adp/2"), std::string::npos) << "no PeerId";
  EXPECT_EQ(warnings.front().find(kHelper + std::string(" (")), std::string::npos) << "the direct one is used";
  EXPECT_NE(warnings.front().find("expected 8 components"), std::string::npos) << "each with the parser's reason";
  EXPECT_TRUE(outward->errors.empty());
  NormalizeMeshConfig(mesh);
  FinishNodeOutward(*outward, mesh);
  EXPECT_EQ(outward->helpers_from, NodeOutward::HelpersFrom::Set);
  EXPECT_EQ(outward->helpers, std::vector<std::string>{kHelper});
  EXPECT_EQ(mesh.bootstrap_peers, std::vector<std::string>{kHelper});
  EXPECT_EQ(HelperPeerIds(*outward), std::vector<std::string>{"QmZyhSEd95N31Az5Fvr9ZJ9Ugarzy5B1pbFfuUXtxEC9Cv"})
      << "the relayed one's PeerId is no helper";
}

// A direct address with a slip in it is not usable either, and the line says what is wrong with it.
TEST(NodeOutwardTest, ADirectAddressWithASlipIsNotUsedAndSaysWhy) {
  const std::string octet = "/ip4/203.0.113.300/udp/443/adp/2/p2p/Qmc1TDTb6K4ymGNKMBHG6c45kxu7qA7TtCXdDfZxupStTj";
  const std::string wire = "/ip4/203.0.113.20/udp/443/adp/3/p2p/Qmc1TDTb6K4ymGNKMBHG6c45kxu7qA7TtCXdDfZxupStTj";
  const std::string named = std::string(kHelper) + "," + octet + "," + wire;
  auto ask = ReadNodeOutwardAsk(Object{}, named.c_str(), nullptr);
  ASSERT_TRUE(ask);
  MeshConfig mesh;
  std::vector<std::string> warnings;
  auto outward = ApplyNodeOutward(*ask, mesh, false, warnings);
  ASSERT_TRUE(outward) << outward.error().message;
  ASSERT_EQ(warnings.size(), 1u);
  EXPECT_NE(warnings.front().find("not usable direct addresses"), std::string::npos) << warnings.front();
  EXPECT_NE(warnings.front().find(octet + " ("), std::string::npos) << warnings.front();
  EXPECT_NE(warnings.front().find(wire + " (amp addr: wire v3, not ours)"), std::string::npos) << warnings.front();
  FinishNodeOutward(*outward, mesh);
  EXPECT_EQ(outward->helpers, std::vector<std::string>{kHelper});
}

TEST(NodeOutwardTest, TheOldListsRelayedEntriesAreNotUsedEither) {
  MeshConfig mesh;
  mesh.bootstrap_peers = {kRelayed, kOther};
  std::vector<std::string> warnings;
  auto outward = ApplyNodeOutward(NodeOutwardAsk{}, mesh, false, warnings);
  ASSERT_TRUE(outward) << outward.error().message;
  ASSERT_EQ(warnings.size(), 1u);
  EXPECT_NE(warnings.front().find(kRelayed), std::string::npos);
  FinishNodeOutward(*outward, mesh);
  EXPECT_EQ(outward->helpers, std::vector<std::string>{kOther});
}

// An empty list would mean the default helpers: a list with no usable direct address runs with none, not the
// default ones, and says so at ERROR with how to fix it. The node still starts.
TEST(NodeOutwardTest, HelpersWithNoUsableDirectAddressRunWithNoneAndSaySo) {
  for (const bool from_env : {true, false}) {
    auto ask = from_env ? ReadNodeOutwardAsk(Object{}, kRelayed, nullptr)
                        : ReadNodeOutwardAsk(NodeSection("helpers", Strings({kRelayed})), nullptr, nullptr);
    ASSERT_TRUE(ask);
    MeshConfig mesh;
    const NodeOutward outward = Resolve(*ask, mesh);
    const std::string where = from_env ? "env" : "file";
    EXPECT_EQ(outward.helpers_from, NodeOutward::HelpersFrom::None) << where;
    EXPECT_TRUE(outward.helpers.empty()) << where;
    EXPECT_TRUE(mesh.bootstrap_peers.empty()) << where << ": not the default helpers";
    ASSERT_EQ(outward.errors.size(), 1u) << where;
    EXPECT_NE(outward.errors.front().find(kRelayed), std::string::npos) << outward.errors.front();
    EXPECT_NE(outward.errors.front().find("usable direct address"), std::string::npos) << outward.errors.front();
    EXPECT_NE(outward.errors.front().find("the relay's own address"), std::string::npos) << "says how to fix it";
  }
  MeshConfig old_list;
  old_list.bootstrap_peers = {kRelayed};
  const NodeOutward outward = Resolve(NodeOutwardAsk{}, old_list);
  EXPECT_EQ(outward.helpers_from, NodeOutward::HelpersFrom::None) << "the old name too";
  EXPECT_TRUE(old_list.bootstrap_peers.empty()) << "the old name too";
  EXPECT_EQ(outward.errors.size(), 1u) << "the old name too";
}

TEST(NodeOutwardTest, TheEnvironmentWinsOverTheFile) {
  Object node = NodeSection("helpers", Strings({kOther}));
  node.set("listed", true);
  auto ask = ReadNodeOutwardAsk(node, kHelper, "off");
  ASSERT_TRUE(ask);
  EXPECT_EQ(*ask->helpers, std::vector<std::string>{kHelper});
  EXPECT_EQ(ask->listed, false);
}

TEST(NodeOutwardTest, ListedSetReplacesMeshPublish) {
  NodeOutwardAsk ask;
  ask.listed = false;
  MeshConfig mesh;
  mesh.mesh_publish = true;
  std::vector<std::string> warnings;
  auto outward = ApplyNodeOutward(ask, mesh, true, warnings);
  ASSERT_TRUE(outward);
  EXPECT_FALSE(mesh.mesh_publish);
  EXPECT_FALSE(outward->listed);
  EXPECT_TRUE(outward->listed_set);
  ASSERT_EQ(warnings.size(), 1u);
  EXPECT_NE(warnings.front().find("PP_NODE_MESH_PUBLISH"), std::string::npos);
}

TEST(NodeOutwardTest, ListedOffWithTheDhtOnIsRefusedNamingBoth) {
  NodeOutwardAsk ask;
  ask.listed = false;
  MeshConfig mesh;
  mesh.capabilities.dht = true;
  std::vector<std::string> warnings;
  auto outward = ApplyNodeOutward(ask, mesh, false, warnings);
  ASSERT_FALSE(outward);
  EXPECT_NE(outward.error().message.find("PP_NODE_LISTED"), std::string::npos);
  EXPECT_NE(outward.error().message.find("PP_NODE_CAP_DHT"), std::string::npos);
}

TEST(NodeOutwardTest, ListedNotSetWithTheDhtOnWorksAsToday) {
  MeshConfig mesh;
  mesh.capabilities.dht = true;
  mesh.mesh_publish = false;
  std::vector<std::string> warnings;
  auto outward = ApplyNodeOutward(NodeOutwardAsk{}, mesh, false, warnings);
  ASSERT_TRUE(outward);
  EXPECT_FALSE(outward->listed);
  EXPECT_TRUE(mesh.capabilities.dht);
}

TEST(NodeOutwardTest, ValuesNotOfTheirFormAreRefused) {
  EXPECT_FALSE(ReadNodeOutwardAsk(NodeSection("helpers", Value(std::string(kHelper))), nullptr, nullptr));
  EXPECT_FALSE(ReadNodeOutwardAsk(NodeSection("listed", Value(std::string("yes"))), nullptr, nullptr));
  EXPECT_FALSE(ReadNodeOutwardAsk(Object{}, nullptr, "maybe"));
}
