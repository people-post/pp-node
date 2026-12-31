#include "app/NodeReach.h"

#include <gtest/gtest.h>

namespace pp::node {
namespace {

// HN007: a relayed node offers no media relay; every other path keeps what is configured.
TEST(NodeReachTest, TheMediaRelayStopsOnlyOnTheRelayedRung) {
  EXPECT_FALSE(MediaRelayServesOn(true, "relayed"));
  EXPECT_TRUE(MediaRelayServesOn(true, "direct"));
  EXPECT_TRUE(MediaRelayServesOn(true, "mapped"));
  EXPECT_TRUE(MediaRelayServesOn(true, "unreachable"));
  EXPECT_TRUE(MediaRelayServesOn(true, "unknown")) << "while it climbs: as configured";
  EXPECT_FALSE(MediaRelayServesOn(false, "direct")) << "never turned on when not configured";
}

// HN008: three answers. Direct covers the mesh's direct and mapped paths; each other answer has a reason and a try.
TEST(NodeReachTest, ThreeAnswersEachWithAReasonAndOneThingToTry) {
  EXPECT_EQ(ReachWordsFor("direct", "").answer, "direct");
  const ReachWords mapped = ReachWordsFor("mapped", "");
  EXPECT_EQ(mapped.answer, "direct");
  EXPECT_EQ(mapped.text, "Reachable directly.");
  EXPECT_TRUE(mapped.reason.empty());
  EXPECT_TRUE(mapped.to_try.empty());

  const ReachWords relayed = ReachWordsFor("relayed", "double_nat");
  EXPECT_EQ(relayed.answer, "public_node");
  EXPECT_EQ(relayed.text, "Reachable through a public node.");
  EXPECT_NE(relayed.reason.find("two routers"), std::string::npos);
  EXPECT_FALSE(relayed.to_try.empty());

  for (const char* reason : {"no_router_protocol", "mapping_refused", "double_nat", "carrier_nat", "no_public_node",
                             "probe_unanswered", "forward_unverified"}) {
    const ReachWords words = ReachWordsFor("unreachable", reason);
    EXPECT_EQ(words.answer, "not_reachable") << reason;
    EXPECT_EQ(words.text, "Not reachable.") << reason;
    EXPECT_FALSE(words.reason.empty()) << reason;
    EXPECT_FALSE(words.to_try.empty()) << reason;
  }
  const ReachWords unknown_reason = ReachWordsFor("unreachable", "something_new");
  EXPECT_TRUE(unknown_reason.reason.empty()) << "a reason from a newer mesh: no sentence made up";
  EXPECT_FALSE(unknown_reason.to_try.empty());

  EXPECT_EQ(ReachWordsFor("unknown", "").answer, "checking");
  EXPECT_EQ(ReachWordsFor("", "").answer, "checking");
}

// hn5's relayed rung, HN009's helpers: every configured seed with a PeerId is one to park on, a seed the park waits
// on, and an introducer; a node only the directory listed is none of these.
TEST(NodeReachTest, TheHopPolicyParksOnTheHelpersOnly) {
  std::vector<mesh::MeshSeed> seeds(4);
  seeds[0].peer_id = "QmDirectoryNode";
  seeds[0].multiaddr = "/ip4/192.0.2.1/udp/4001/amp/p2p/QmDirectoryNode";
  seeds[0].origin = mesh::MeshSeedOrigin::DirectoryNode;
  seeds[1].multiaddr = "/ip4/192.0.2.2/udp/4001/amp"; // no PeerId yet: nothing to park on
  seeds[2].peer_id = "QmHelper";
  seeds[2].multiaddr = "/ip4/192.0.2.3/udp/4001/amp/p2p/QmHelper";
  seeds[3].peer_id = "QmSecondHelper";

  const mesh::MeshHopPolicy policy = NodeHopPolicy(seeds);
  ASSERT_EQ(policy.candidates.size(), 2u);
  EXPECT_EQ(policy.candidates[0].peer_id, "QmHelper") << "the seeds' order";
  EXPECT_EQ(policy.candidates[0].multiaddr, seeds[2].multiaddr);
  EXPECT_EQ(policy.candidates[1].peer_id, "QmSecondHelper");
  for (const mesh::MeshHopCandidate& hop : policy.candidates) {
    EXPECT_NE(hop.roles & mesh::kReachRoleRendezvous, 0u) << hop.peer_id << ": parked on";
    EXPECT_NE(hop.roles & mesh::kReachRoleSeed, 0u) << hop.peer_id << ": the park waits on it";
    EXPECT_NE(hop.roles & mesh::kReachRoleIntroducer, 0u) << hop.peer_id << ": introduces a punch";
  }
  EXPECT_TRUE(NodeHopPolicy({}).candidates.empty());
}

// The configured Amp port reaches the mesh as exactly that port, which the mesh binds as a named port (a reopen keeps
// it or fails; pp-cpp-amp's AReopenOfANamedPortNowHeldFailsNeverOpensDeaf). Unset is 0, a port the system picks; a
// number that is no UDP port is refused, never cut down to another port.
TEST(NodeReachTest, TheConfiguredAmpPortIsTheMeshsPortExactly) {
  EXPECT_EQ(AmpUdpPortFor(443), std::optional<uint16_t>(443));
  EXPECT_EQ(AmpUdpPortFor(1), std::optional<uint16_t>(1));
  EXPECT_EQ(AmpUdpPortFor(65535), std::optional<uint16_t>(65535));
  EXPECT_EQ(AmpUdpPortFor(0), std::optional<uint16_t>(0)) << "unset: the system picks";
  EXPECT_EQ(AmpUdpPortFor(-1), std::optional<uint16_t>(0));
  EXPECT_EQ(AmpUdpPortFor(65536), std::nullopt) << "not cut down to port 0";
  EXPECT_EQ(AmpUdpPortFor(66979), std::nullopt) << "not cut down to port 1443";
}

} // namespace
} // namespace pp::node
