#include "../StoreWarningGate.h"

#include <gtest/gtest.h>

namespace pp::node::store {
namespace {

// The first at once, then one a minute carrying how many went at debug between: a failure the peers meet at their
// own rate writes warnings at the gate's.
TEST(StoreWarningGateTest, TheFirstWarnsThenOneAMinuteWithTheCountHeldBetween) {
  StoreWarningGate gate(60'000);
  const auto first = gate.Take(1'000);
  EXPECT_TRUE(first.warn);
  EXPECT_EQ(first.held, 0u);

  for (int64_t t = 1'001; t < 61'000; t += 100) {
    EXPECT_FALSE(gate.Take(t).warn) << t;
  }
  const auto next = gate.Take(61'000); // a minute after the last warning
  EXPECT_TRUE(next.warn);
  EXPECT_EQ(next.held, 600u);

  EXPECT_FALSE(gate.Take(61'001).warn);
  const auto later = gate.Take(500'000); // a long quiet: the next warns at once, with what was held
  EXPECT_TRUE(later.warn);
  EXPECT_EQ(later.held, 1u);
}

TEST(StoreWarningGateTest, OneAloneAfterAQuietGapWarnsWithNothingHeld) {
  StoreWarningGate gate(60'000);
  EXPECT_TRUE(gate.Take(0).warn);
  const auto again = gate.Take(60'000);
  EXPECT_TRUE(again.warn);
  EXPECT_EQ(again.held, 0u);
}

} // namespace
} // namespace pp::node::store
