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

} // namespace
} // namespace pp::node
