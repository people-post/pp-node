#include "app/NodeOwnerStatus.h"

#include "common/ValueJson.h"

#include <gtest/gtest.h>

#include <string>

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;
using pp::common::Object;

namespace {

using pp::node::NodeOwnerStatus;
using pp::node::OwnerStatusLine;

constexpr int64_t kHourMs = 60LL * 60 * 1000;
constexpr int64_t kDayMs = 24 * kHourMs;
// 2026-12-18 00:00 UTC.
constexpr int64_t kDay = 1797552000000LL;

std::string Find(const std::vector<OwnerStatusLine>& lines, const std::string& heading) {
  for (const OwnerStatusLine& line : lines) {
    if (line.heading == heading) {
      return line.text;
    }
  }
  return {};
}

NodeOwnerStatus Running() {
  NodeOwnerStatus status;
  status.started_at_ms = kDay + 9 * kHourMs;
  status.version = "11.1.0";
  return status;
}

// HN006: up says since when, the version, and whether an update is due, in words.
TEST(NodeOwnerStatusTest, UpSaysSinceWhenAndTheVersion) {
  NodeOwnerStatus status = Running();
  std::string up = Find(pp::node::OwnerStatusLines(status, status.started_at_ms + 3 * kHourMs), "Up");
  EXPECT_NE(up.find("Running for 3 hours, since 2026-12-18 09:00 UTC."), std::string::npos) << up;
  EXPECT_NE(up.find("Version 11.1.0."), std::string::npos) << up;
  EXPECT_NE(up.find("No update is due."), std::string::npos) << up;

  status.update_due = "the relay it registers at takes pp-node 12.0.0 or newer.";
  up = Find(pp::node::OwnerStatusLines(status, status.started_at_ms + 3 * kDayMs), "Up");
  EXPECT_NE(up.find("Running for 3 days"), std::string::npos) << up;
  EXPECT_NE(up.find("An update is due: the relay it registers at takes pp-node 12.0.0"), std::string::npos) << up;
}

// What can't be read is left out, never shown as zero: a node without the relay role has no "In use" line.
TEST(NodeOwnerStatusTest, InUseOnlyWhatCanBeRead) {
  NodeOwnerStatus status = Running();
  EXPECT_EQ(Find(pp::node::OwnerStatusLines(status, status.started_at_ms), "In use"), "");

  status.in_use.accounts = 3;
  status.in_use.messages_held = 1;
  std::string use = Find(pp::node::OwnerStatusLines(status, status.started_at_ms), "In use");
  EXPECT_EQ(use, "3 accounts registered (you and your friends); 1 message waiting to be fetched.");

  status.in_use.calls_now = 0;
  status.in_use.calls_today = 1;
  status.in_use.relayed_bytes_today = 12'400'000;
  use = Find(pp::node::OwnerStatusLines(status, status.started_at_ms), "In use");
  EXPECT_NE(use.find("0 calls relayed now; 1 call relayed today (UTC); 12 MB of call media relayed today (UTC)."),
            std::string::npos)
      << use;
}

// Payment says the price and whether the node can count payments, and why not (projects/relay-payment § 4).
TEST(NodeOwnerStatusTest, PaymentSaysWhetherItCanTakeIt) {
  NodeOwnerStatus status = Running();
  status.payment = NodeOwnerStatus::Payment{};
  EXPECT_EQ(Find(pp::node::OwnerStatusLines(status, 0), "Payment"), "Free for your friends: no price is set.");
  EXPECT_TRUE(pp::node::PaymentAnswerFor(*status.payment).can_take);

  status.payment->price_minor = 250;
  status.payment->currency = "pp_credit";
  status.payment->offer_network = "pp-devnet";
  status.payment->networks = {{"pp-devnet", true, ""}};
  std::string pay = Find(pp::node::OwnerStatusLines(status, 0), "Payment");
  EXPECT_EQ(pay, "Your friends pay 2.50 pp_credit a month, on pp-devnet. The node can count their payments.");

  status.payment->networks = {{"pp-devnet", false, "ledger_unreachable"}};
  pay = Find(pp::node::OwnerStatusLines(status, 0), "Payment");
  EXPECT_NE(pay.find("can't count payments now (ledger_unreachable)"), std::string::npos) << pay;

  status.payment->networks = {};
  EXPECT_EQ(pp::node::PaymentAnswerFor(*status.payment).why_not, "no_network")
      << "an offer on a network the relay doesn't know";
}

// `/status` carries the same, as keys.
TEST(NodeOwnerStatusTest, StatusKeys) {
  NodeOwnerStatus status = Running();
  status.in_use.accounts = 2;
  status.payment = NodeOwnerStatus::Payment{};
  status.payment->price_minor = 500;
  status.payment->currency = "pp_credit";
  status.payment->offer_network = "pp-devnet";
  status.payment->networks = {{"pp-devnet", false, "history_in_doubt"}};
  Object out;
  pp::node::AddOwnerStatus(out, status);
  EXPECT_EQ(out.getString("version").value_or(""), "11.1.0");
  EXPECT_EQ(out.getIf<int64_t>("started_at_ms").value_or(0), status.started_at_ms);
  EXPECT_FALSE(out.contains("update_due"));
  const Object* use = out.getObject("in_use");
  ASSERT_TRUE(use);
  EXPECT_EQ(use->getIf<int64_t>("accounts").value_or(-1), 2);
  EXPECT_FALSE(use->contains("messages_held")) << "not read: left out";
  const Object* pay = out.getObject("payment");
  ASSERT_TRUE(pay);
  EXPECT_EQ(pay->getIf<bool>("can_take_payment").value_or(true), false);
  EXPECT_EQ(pay->getString("why_not").value_or(""), "history_in_doubt");
  EXPECT_EQ(pay->getString("network").value_or(""), "pp-devnet");
}

// A count since start becomes a count since 00:00 UTC; a counter that goes back keeps what it had counted.
TEST(NodeOwnerStatusTest, DayCount) {
  pp::node::NodeDayCount count(kDay + 9 * kHourMs);
  EXPECT_EQ(count.Today(100, kDay + 10 * kHourMs), 100u) << "started today: everything is today's";
  EXPECT_EQ(count.Today(400, kDay + 23 * kHourMs), 400u);
  EXPECT_EQ(count.Today(450, kDay + kDayMs + kHourMs), 50u) << "the next day counts from the last reading before it";
  EXPECT_EQ(count.Today(30, kDay + kDayMs + 2 * kHourMs), 80u) << "the counter went back: today's 50 are kept";
  EXPECT_EQ(count.Today(40, kDay + 2 * kDayMs), 10u) << "a new day counts from the day before's last reading";
  EXPECT_EQ(count.Today(45, kDay + 2 * kDayMs + kHourMs), 15u);
}

} // namespace
