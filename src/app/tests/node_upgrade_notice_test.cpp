#include "app/NodeUpgradeNotice.h"

#include <gtest/gtest.h>

#include <string>

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

namespace {

// A relay answering 426 `client_upgrade_required` is told to the operator once per relay per run, in plain words.
TEST(NodeUpgradeNoticeTest, OnceForEachRelay) {
  pp::node::NodeUpgradeNotice notice;
  EXPECT_TRUE(notice.Note("https://relay-a.example/api/relay"));
  EXPECT_FALSE(notice.Note("https://relay-a.example/api/relay")) << "each heartbeat after the first says nothing";
  EXPECT_TRUE(notice.Note("https://relay-b.example/api/relay")) << "another relay is another cause";
}

TEST(NodeUpgradeNoticeTest, SaysThisNodeIsTooOldForThatRelay) {
  const std::string message = pp::node::NodeUpgradeNotice::Message("https://relay-a.example/api/relay");
  EXPECT_NE(message.find("this pp-node is too old for the relay at https://relay-a.example/api/relay: upgrade it"),
            std::string::npos)
      << message;
}

// The owner's page says why an update is due: the first relay that said 426.
TEST(NodeUpgradeNoticeTest, DueSaysWhy) {
  pp::node::NodeUpgradeNotice notice;
  EXPECT_EQ(notice.Due(), "") << "nothing noted: no update is due";
  notice.Note("https://relay-a.example/api/relay");
  notice.Note("https://relay-b.example/api/relay");
  EXPECT_NE(notice.Due().find("relay-a.example"), std::string::npos) << notice.Due();
}

// HN011: a 426 holds the directory's calls back for a day, then the node asks once a day; a call that goes through
// clears it.
TEST(NodeUpgradeNoticeTest, A426HoldsTheCallsForADay) {
  int64_t now = 5'000;
  pp::node::NodeUpgradeNotice notice([&now]() { return now; });
  EXPECT_FALSE(notice.CallsHeld()) << "nothing noted";
  notice.Note("https://relay-a.example/api/relay");
  EXPECT_TRUE(notice.CallsHeld());
  now += pp::node::NodeUpgradeNotice::kHoldMs - 1;
  EXPECT_TRUE(notice.CallsHeld());
  now += 1;
  EXPECT_FALSE(notice.CallsHeld()) << "a day on: one more try";
  EXPECT_FALSE(notice.Note("https://relay-a.example/api/relay")) << "the same relay again: no second ERROR";
  EXPECT_TRUE(notice.CallsHeld()) << "and another day held";
  notice.Cleared();
  EXPECT_FALSE(notice.CallsHeld());
  EXPECT_EQ(notice.Due(), "") << "it went through: nothing due";
}

} // namespace
