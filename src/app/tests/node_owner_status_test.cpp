#include "app/NodeOwnerStatus.h"
#include "node/TokenUnits.h"

#include "common/ValueJson.h"
#include "core/net/RelayOwner.h"

#include <gtest/gtest.h>

#include <optional>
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

  status.payment->price_minor = 2500000;
  status.payment->currency = "pp_credit";
  status.payment->offer_network = "pp-devnet";
  status.payment->networks = {{"pp-devnet", true, ""}};
  std::string pay = Find(pp::node::OwnerStatusLines(status, 0), "Payment");
  EXPECT_EQ(pay, "Your friends pay 2.5 PP tokens a month, on pp-devnet. The node can count their payments.");
  status.payment->price_minor = 250;
  EXPECT_EQ(
      Find(pp::node::OwnerStatusLines(status, 0), "Payment").rfind("Your friends pay 0.00025 PP tokens a month", 0), 0u)
      << "in the token's units, not in base units";

  status.payment->networks = {{"pp-devnet", false, "ledger_unreachable"}};
  pay = Find(pp::node::OwnerStatusLines(status, 0), "Payment");
  EXPECT_NE(pay.find("can't count payments now (ledger_unreachable)"), std::string::npos) << pay;

  status.payment->networks = {};
  EXPECT_EQ(pp::node::PaymentAnswerFor(*status.payment).why_not, "no_network")
      << "an offer on a network the relay doesn't know";
}

// An amount reads in its token's units, exactly (pp-specs node-services NS021): six decimals, trailing zeros dropped,
// no point when whole, over the whole 64-bit range.
TEST(TokenUnitsTest, AnAmountReadsInItsTokensUnits) {
  using pp::node::AmountInUnits;
  EXPECT_EQ(pp::node::TokenDecimals("pp_credit"), 6);
  EXPECT_EQ(AmountInUnits(0, 6), "0");
  EXPECT_EQ(AmountInUnits(1, 6), "0.000001");
  EXPECT_EQ(AmountInUnits(500, 6), "0.0005");
  EXPECT_EQ(AmountInUnits(999999, 6), "0.999999");
  EXPECT_EQ(AmountInUnits(1000000, 6), "1");
  EXPECT_EQ(AmountInUnits(1500000, 6), "1.5");
  EXPECT_EQ(AmountInUnits(10000000, 6), "10");
  EXPECT_EQ(AmountInUnits(10000001, 6), "10.000001");
  EXPECT_EQ(AmountInUnits(1537228672809129301, 6), "1537228672809.129301") << "the highest price an offer may ask";
  EXPECT_EQ(AmountInUnits(9223372036854775807, 6), "9223372036854.775807");
  EXPECT_EQ(AmountInUnits(18446744073709551615u, 6), "18446744073709.551615");
  EXPECT_EQ(AmountInUnits(1500000, 0), "1500000");
  EXPECT_EQ(AmountInUnits(1, 18), "0.000000000000000001");
  EXPECT_EQ(AmountInUnits(18446744073709551615u, 18), "18.446744073709551615");
}

// Beside an amount stands the unit's working name, held once: the singular for exactly one unit, the plural for every
// other amount, 0 and fractions included. Never the id, and never "base unit".
TEST(TokenUnitsTest, TheNativeTokensAmountCarriesItsUnitName) {
  using pp::node::AmountText;
  EXPECT_EQ(AmountText(0, "pp_credit"), "0 PP tokens");
  EXPECT_EQ(AmountText(1, "pp_credit"), "0.000001 PP tokens");
  EXPECT_EQ(AmountText(500, "pp_credit"), "0.0005 PP tokens");
  EXPECT_EQ(AmountText(999999, "pp_credit"), "0.999999 PP tokens");
  EXPECT_EQ(AmountText(1000000, "pp_credit"), "1 PP token") << "exactly one: the singular";
  EXPECT_EQ(AmountText(1000001, "pp_credit"), "1.000001 PP tokens");
  EXPECT_EQ(AmountText(1500000, "pp_credit"), "1.5 PP tokens");
  EXPECT_EQ(AmountText(2000000, "pp_credit"), "2 PP tokens");
  EXPECT_EQ(AmountText(10000000, "pp_credit"), "10 PP tokens") << "ten is not one";
  EXPECT_EQ(AmountText(1000000, pp::node::kNativeTokenId), std::string("1 ").append(pp::node::kNativeTokenUnitName));
  EXPECT_EQ(AmountText(2000000, pp::node::kNativeTokenId),
            std::string("2 ").append(pp::node::kNativeTokenUnitNamePlural));
}

// An id not known here as a token is not cut into units: its number stands as the record holds it, with the id after
// it; with no id, the number alone.
TEST(TokenUnitsTest, AnotherIdsAmountStandsAsTheRecordHoldsIt) {
  using pp::node::AmountText;
  EXPECT_EQ(AmountText(1500000, "other_token"), "1500000 other_token");
  EXPECT_EQ(AmountText(1, "other_token"), "1 other_token");
  EXPECT_EQ(AmountText(0, "other_token"), "0 other_token");
  EXPECT_EQ(AmountText(18446744073709551615u, "other_token"), "18446744073709551615 other_token");
  EXPECT_EQ(AmountText(1500000, ""), "1500000");
  EXPECT_EQ(AmountText(1000000, ""), "1000000") << "no id: not one unit of anything";
  EXPECT_EQ(AmountText(1500000, "PP_CREDIT"), "1500000 PP_CREDIT") << "the id is matched exactly";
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

// projects/store DESIGN § 11: the store's line, in words; its keys on /status.
TEST(NodeOwnerStatusTest, TheStoreLineAndTheEndNotice) {
  NodeOwnerStatus status = Running();
  EXPECT_EQ(Find(pp::node::OwnerStatusLines(status, status.started_at_ms), "Store"), "") << "no store: no line";

  NodeOwnerStatus::Store store;
  store.blobs = 3;
  store.bytes = 400'000'000;
  store.budget_bytes = 2'000'000'000;
  store.largest_account_bytes = 300'000'000;
  status.store = store;
  std::string line = Find(pp::node::OwnerStatusLines(status, status.started_at_ms), "Store");
  EXPECT_NE(line.find("On. 3 files, 400 MB of 2.0 GB; the most one account keeps is 75%."), std::string::npos) << line;
  EXPECT_NE(line.find("Files move only on direct or punched links."), std::string::npos) << line;
  EXPECT_EQ(line.find("damaged"), std::string::npos) << line;

  status.store->full = true;
  status.store->reached_through_public_node = true;
  status.store->damaged_chunks = 1;
  status.store->reports = 2;
  line = Find(pp::node::OwnerStatusLines(status, status.started_at_ms), "Store");
  EXPECT_EQ(line.rfind("Full: it takes nothing new.", 0), 0u) << line;
  EXPECT_NE(line.find("reached only through public nodes"), std::string::npos) << line;
  EXPECT_NE(line.find("1 damaged piece waiting"), std::string::npos) << line;
  EXPECT_NE(line.find("2 reports of public files waiting"), std::string::npos) << line;

  Object out;
  pp::node::AddOwnerStatus(out, status);
  const Object* keys = out.getObject("store");
  ASSERT_TRUE(keys);
  EXPECT_EQ(keys->getIf<bool>("on").value_or(false), true);
  EXPECT_EQ(keys->getIf<bool>("full").value_or(false), true);
  EXPECT_EQ(keys->getIf<int64_t>("bytes").value_or(0), 400'000'000);
  EXPECT_EQ(keys->getIf<int64_t>("reports").value_or(0), 2);
  EXPECT_DOUBLE_EQ(keys->getIf<double>("largest_account_share").value_or(0), 0.75);
  EXPECT_FALSE(out.contains("ends_at"));

  status.store = NodeOwnerStatus::Store{};
  status.store->on = false;
  status.ends_at = kDay + 30 * kDayMs;
  const auto lines = pp::node::OwnerStatusLines(status, status.started_at_ms);
  EXPECT_EQ(Find(lines, "Store").rfind("Off (node.store.enabled)", 0), 0u) << Find(lines, "Store");
  EXPECT_NE(Find(lines, "Ending").find("ends on 2027-01-17 00:00 UTC"), std::string::npos) << Find(lines, "Ending");
  Object off;
  pp::node::AddOwnerStatus(off, status);
  ASSERT_TRUE(off.getObject("store"));
  EXPECT_FALSE(off.getObject("store")->contains("bytes"));
  EXPECT_EQ(off.getIf<int64_t>("ends_at").value_or(0), kDay + 30 * kDayMs);
}

} // namespace

// pp-specs OWNER_STATUS.md § `owner-status`: data only, what can't be read left out; `update_due` a bool; the reach
// with `evidence_at` only on the direct and mapped paths; nothing of the store but `on` while it is off.
TEST(NodeOwnerStatusTest, TheAnswerOverAmpIsDataOnly) {
  NodeOwnerStatus status = Running();
  pp::node::ReachFacts reach;
  reach.path = "relayed";
  reach.reason = "no_router_protocol";
  reach.basis = "probed";
  reach.evidence_at_ms = kDay;
  reach.address = "203.0.113.7:4001";
  Object answer = pp::node::OwnerStatusAnswer(status, reach, kDay + 10 * kHourMs);
  EXPECT_EQ(answer.getIf<int64_t>("schema_version").value_or(0), 1);
  EXPECT_EQ(answer.getIf<int64_t>("checked_at").value_or(0), kDay + 10 * kHourMs);
  EXPECT_EQ(answer.getString("version").value_or(""), "11.1.0");
  EXPECT_EQ(answer.getIf<int64_t>("started_at").value_or(0), kDay + 9 * kHourMs);
  EXPECT_EQ(answer.getIf<bool>("update_due"), std::optional<bool>(false));
  EXPECT_FALSE(answer.contains("ends_at"));
  EXPECT_FALSE(answer.contains("store")) << "a node without the store";
  const Object* seen = answer.getObject("reach");
  ASSERT_TRUE(seen);
  EXPECT_EQ(seen->getString("answer").value_or(""), "public_node");
  EXPECT_EQ(seen->getString("path").value_or(""), "relayed");
  EXPECT_EQ(seen->getString("reason").value_or(""), "no_router_protocol");
  EXPECT_EQ(seen->getString("basis").value_or(""), "probed");
  EXPECT_FALSE(seen->contains("evidence_at")) << "only on the direct and mapped paths";
  EXPECT_FALSE(seen->contains("mapping"));
  EXPECT_FALSE(seen->contains("address")) << "no addresses";
  const Object* use = answer.getObject("in_use");
  ASSERT_TRUE(use);
  EXPECT_FALSE(use->contains("accounts")) << "left out while it can't be read";

  status.update_due = "the relay it registers at takes pp-node 12.0.0 or newer.";
  status.in_use.accounts = 3;
  status.in_use.calls_today = 2;
  status.ends_at = kDay + 30 * kDayMs;
  status.store = NodeOwnerStatus::Store{};
  status.store->on = false;
  reach.path = "mapped";
  reach.reason.clear();
  reach.mapping = "upnp";
  answer = pp::node::OwnerStatusAnswer(status, reach, kDay + 10 * kHourMs);
  EXPECT_EQ(answer.getIf<bool>("update_due"), std::optional<bool>(true)) << "whether, not the sentence";
  EXPECT_EQ(answer.getIf<int64_t>("ends_at").value_or(0), kDay + 30 * kDayMs);
  seen = answer.getObject("reach");
  ASSERT_TRUE(seen);
  EXPECT_EQ(seen->getString("answer").value_or(""), "direct");
  EXPECT_EQ(seen->getString("mapping").value_or(""), "upnp");
  EXPECT_EQ(seen->getIf<int64_t>("evidence_at").value_or(0), kDay);
  EXPECT_FALSE(seen->contains("reason"));
  use = answer.getObject("in_use");
  ASSERT_TRUE(use);
  EXPECT_EQ(use->getIf<int64_t>("accounts").value_or(0), 3);
  EXPECT_EQ(use->getIf<int64_t>("calls_today").value_or(0), 2);
  EXPECT_FALSE(use->contains("messages_held"));
  const Object* store = answer.getObject("store");
  ASSERT_TRUE(store);
  EXPECT_EQ(store->getIf<bool>("on"), std::optional<bool>(false));
  EXPECT_FALSE(store->contains("blobs")) << "off: only `on`";

  status.store = NodeOwnerStatus::Store{};
  status.store->blobs = 3;
  status.store->bytes = 400;
  status.store->budget_bytes = 2000;
  store = (answer = pp::node::OwnerStatusAnswer(status, reach, kDay)).getObject("store");
  ASSERT_TRUE(store);
  EXPECT_EQ(store->getIf<bool>("full"), std::optional<bool>(false));
  EXPECT_EQ(store->getIf<int64_t>("blobs").value_or(0), 3);
  EXPECT_EQ(store->getIf<int64_t>("bytes").value_or(0), 400);
  EXPECT_EQ(store->getIf<int64_t>("budget_bytes").value_or(0), 2000);

  // The app reads it with core's reader (pp-cpp-core RelayOwner.h): every value as written.
  const auto read = RelayOwnerStatusFromJson(answer);
  ASSERT_TRUE(read) << read.error().message;
  EXPECT_EQ(read->checked_at, kDay);
  EXPECT_EQ(read->version, std::optional<std::string>("11.1.0"));
  EXPECT_EQ(read->update_due, std::optional<bool>(true));
  EXPECT_EQ(read->ends_at, std::optional<int64_t>(kDay + 30 * kDayMs));
  ASSERT_TRUE(read->reach);
  EXPECT_EQ(read->reach->answer, RelayReachAnswer::kDirect);
  EXPECT_EQ(read->reach->path, RelayReachPath::kMapped);
  EXPECT_EQ(read->reach->basis, RelayReachBasis::kProbed);
  EXPECT_EQ(read->reach->mapping, RelayReachMapping::kUpnp);
  EXPECT_EQ(read->reach->evidence_at, std::optional<int64_t>(kDay));
  ASSERT_TRUE(read->in_use);
  EXPECT_EQ(read->in_use->accounts, std::optional<uint64_t>(3));
  EXPECT_FALSE(read->in_use->messages_held);
  ASSERT_TRUE(read->store);
  EXPECT_EQ(read->store->bytes, std::optional<uint64_t>(400));
  EXPECT_EQ(RelayOwnerStatusToJson(*read), answer) << "nothing core does not know";
}
