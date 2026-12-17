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

} // namespace
} // namespace pp::node
