// The relay's payment watcher on a fake ledger (pp-specs PAYMENT.md § What the relay counts; projects/relay-payment):
// a reference is read for from the final height when its quote is made, final native transfers whose meta is a kept
// reference are counted once and add up, a quote is credited once, and the relay stops taking payment while the
// ledger isn't the network its card names or its history is in doubt.

#include "node/relay/PaymentWatcher.h"

#include "FakePaymentLedger.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "node/Names.h"

using namespace ::pp::core;
using namespace pp::node;
namespace fs = std::filesystem;

namespace {

using Reason = pp::core::RelayPaymentUnavailableReason;

using relay::testing::FakeLedger;
using relay::testing::Hash;
using relay::testing::kNetwork;
using relay::testing::kPayTo;
using relay::testing::Pay;

constexpr int64_t kNow = 1796169600000; // 2026-12-02
constexpr int64_t kHour = 60 * 60 * 1000;
constexpr int64_t kDay = 24 * kHour;

class PaymentWatcherTest : public ::testing::Test {
protected:
  void SetUp() override {
    store_ = std::shared_ptr<relay::PaymentStore>(std::move(relay::PaymentStore::Open(dir_.string()).value()));
    watcher_ = std::make_unique<relay::PaymentWatcher>(
        store_, relay::PaymentWatcher::Options{
                    .ledger = [this](const std::string& network) -> std::shared_ptr<relay::PaymentLedger> {
                      return has_card_ && network == kNetwork ? ledger_ : nullptr;
                    },
                    .clock = [this] { return now_; },
                    .interval = std::chrono::milliseconds(20000),
                    .max_pages = 50});
  }

  void TearDown() override {
    watcher_.reset();
    store_.reset();
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  /** Makes a quote as the quote call will: its cursor read from the ledger now. */
  relay::PaymentQuote Quote(const std::string& reference, const std::string& account, const uint64_t amount,
                            const uint32_t periods = 1, const int64_t lasts = 24 * kHour) {
    const relay::PaymentTarget target{.network = kNetwork, .pay_to = kPayTo};
    const auto start = watcher_->StartCursor(target);
    const auto* cursor = std::get_if<relay::PaymentCursor>(&start);
    EXPECT_TRUE(cursor) << WhyNot(start).reason;
    relay::PaymentQuote q{.reference = reference,
                          .account_id = account,
                          .network = kNetwork,
                          .pay_to = kPayTo,
                          .amount = amount,
                          .periods = periods,
                          .offer_issued_at_ms = kNow - kDay,
                          .created_ms = now_,
                          .expires_at_ms = now_ + lasts};
    EXPECT_TRUE(store_->PutQuote(q, cursor ? *cursor : relay::PaymentCursor{}));
    return q;
  }

  /** Why StartCursor made no cursor; available when it made one. */
  static relay::PaymentWatcher::Availability WhyNot(const relay::PaymentWatcher::CursorStart& start) {
    const auto* why = std::get_if<relay::PaymentWatcher::Availability>(&start);
    return why ? *why : relay::PaymentWatcher::Availability{};
  }

  relay::PaymentQuote Kept(const std::string& reference) { return store_->Quote(reference).value().value(); }

  int64_t PaidUntil(const std::string& account) { return store_->PaidUntil(account).value(); }

  std::shared_ptr<FakeLedger> ledger_ = std::make_shared<FakeLedger>();
  bool has_card_ = true;
  int64_t now_ = kNow;
  fs::path dir_ = fs::temp_directory_path() /
                  ("pp-relay-pay-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::shared_ptr<relay::PaymentStore> store_;
  std::unique_ptr<relay::PaymentWatcher> watcher_;
};

const std::string kRefA = "pp-pay/1:AAAAAAAAAAAAAAAAAAAAAA";
const std::string kRefB = "pp-pay/1:BBBBBBBBBBBBBBBBBBBBBB";

TEST_F(PaymentWatcherTest, WithNothingOpenItReadsNothing) {
  watcher_->ReadOnce();
  EXPECT_EQ(ledger_->reads, 0);
}

TEST_F(PaymentWatcherTest, AReferenceIsReadFromTheFinalHeightWhenItsQuoteIsMade) {
  ledger_->AddBlock({Pay(kRefA, 100)}); // before the quote: not read
  ledger_->FinalizeAll();
  Quote(kRefA, "alice", 100);
  EXPECT_EQ(store_->Cursor({kNetwork, kPayTo}).value()->next_height, 2u);

  watcher_->ReadOnce();
  EXPECT_FALSE(Kept(kRefA).credited_ms);

  ledger_->AddBlock({Pay(kRefA, 100)});
  watcher_->ReadOnce();
  EXPECT_FALSE(Kept(kRefA).credited_ms) << "not final yet";

  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_EQ(Kept(kRefA).credited_ms, now_);
  EXPECT_EQ(Kept(kRefA).received, 100u);
  EXPECT_EQ(PaidUntil("alice"), now_ + relay::kPeriodMs);
}

TEST_F(PaymentWatcherTest, AShortPaymentIsCompletedByASecondTransferAndCreditedOnce) {
  Quote(kRefA, "alice", 100, /*periods=*/2);
  ledger_->AddBlock({Pay(kRefA, 60)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_FALSE(Kept(kRefA).credited_ms);
  EXPECT_EQ(Kept(kRefA).received, 60u);
  EXPECT_EQ(PaidUntil("alice"), 0);

  ledger_->AddBlock({Pay(kRefA, 50), Pay(kRefA, 70)}); // the second is past the credit: it stays with the provider
  ledger_->FinalizeAll();
  now_ += kHour;
  watcher_->ReadOnce();
  EXPECT_EQ(Kept(kRefA).credited_ms, now_);
  EXPECT_EQ(Kept(kRefA).received, 110u);
  EXPECT_EQ(PaidUntil("alice"), now_ + 2 * relay::kPeriodMs);
}

TEST_F(PaymentWatcherTest, OnlyNativeTransfersWhoseMetaIsAKeptReferenceCount) {
  Quote(kRefA, "alice", 100);
  auto token = Pay(kRefA, 100);
  token.token_id = 7;
  auto opening = Pay(kRefA, 100);
  opening.is_transfer = false;
  ledger_->AddBlock({token, opening, Pay(kRefA + " ", 100), Pay("pp-pay/1:CCCCCCCCCCCCCCCCCCCCCC", 100)});
  ledger_->AddBlock({Pay(kRefA, 100)}, /*account=*/kPayTo + 1); // to another account
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_EQ(Kept(kRefA).received, 0u);
  EXPECT_FALSE(Kept(kRefA).credited_ms);
}

TEST_F(PaymentWatcherTest, ATransferIsCountedOnceEvenWhenReadAgain) {
  Quote(kRefA, "alice", 100);
  const auto start = *store_->Cursor({kNetwork, kPayTo}).value();
  ledger_->AddBlock({Pay(kRefA, 40)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  ASSERT_TRUE(store_->PutCursor({kNetwork, kPayTo}, start)); // as if the page were read again
  watcher_->ReadOnce();
  EXPECT_EQ(Kept(kRefA).received, 40u);
}

TEST_F(PaymentWatcherTest, PaidTimeMovesOnFromTheLaterOfNowAndThePaidTime) {
  Quote(kRefA, "alice", 100);
  Quote(kRefB, "alice", 300, /*periods=*/3);
  ledger_->AddBlock({Pay(kRefA, 100), Pay(kRefB, 300)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_EQ(PaidUntil("alice"), now_ + 4 * relay::kPeriodMs);
}

TEST_F(PaymentWatcherTest, LateIsPaidForSevenDaysThenTheReferenceIsDropped) {
  Quote(kRefA, "alice", 100);
  Quote(kRefB, "bob", 100);
  now_ += kDay + 6 * kDay; // A and B ended 6 days ago: still kept
  ledger_->AddBlock({Pay(kRefA, 100)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_TRUE(Kept(kRefA).credited_ms);

  now_ += 2 * kDay; // 8 days past: both dropped, with the cursor
  ledger_->AddBlock({Pay(kRefB, 100)});
  ledger_->FinalizeAll();
  const int reads = ledger_->reads;
  watcher_->ReadOnce();
  EXPECT_FALSE(store_->Quote(kRefA).value());
  EXPECT_FALSE(store_->Quote(kRefB).value());
  EXPECT_EQ(PaidUntil("bob"), 0);
  EXPECT_FALSE(store_->Cursor({kNetwork, kPayTo}).value());
  EXPECT_EQ(ledger_->reads, reads) << "nothing open: nothing read";
}

TEST_F(PaymentWatcherTest, ACursorIsDroppedWhenItsLastReferenceIsCredited) {
  Quote(kRefA, "alice", 100);
  ledger_->AddBlock({Pay(kRefA, 100)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  watcher_->ReadOnce();
  EXPECT_FALSE(store_->Cursor({kNetwork, kPayTo}).value());
  EXPECT_TRUE(store_->Quote(kRefA).value()) << "kept for its status";
}

TEST_F(PaymentWatcherTest, ItReadsPageAfterPageUpToTheFinalHeight) {
  Quote(kRefA, "alice", 100);
  ledger_->page_blocks = 2;
  for (int i = 0; i < 9; ++i) {
    ledger_->AddBlock();
  }
  ledger_->AddBlock({Pay(kRefA, 100)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_TRUE(Kept(kRefA).credited_ms);
}

TEST_F(PaymentWatcherTest, ARewindBelowTheCursorStopsCrediting) {
  Quote(kRefA, "alice", 100);
  ledger_->AddBlock();
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  ledger_->blocks.back().hash = Hash('x'); // the block the cursor read is not there any more
  ledger_->AddBlock({Pay(kRefA, 100)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_FALSE(Kept(kRefA).credited_ms);
  const auto now = watcher_->Available(kNetwork);
  EXPECT_FALSE(now.available);
  EXPECT_NE(now.reason.find("in doubt"), std::string::npos) << now.reason;
  EXPECT_EQ(now.code, Reason::kHistoryInDoubt);
  EXPECT_EQ(WhyNot(watcher_->StartCursor({kNetwork, kPayTo})).code, Reason::kHistoryInDoubt)
      << "no quote while stopped";
}

TEST_F(PaymentWatcherTest, AfterARewindAnOperatorRereadsFromABlockAndNothingCountsTwice) {
  Quote(kRefA, "alice", 100);
  Quote(kRefB, "bob", 100);
  ledger_->AddBlock({Pay(kRefA, 100)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  const int64_t alice_paid = PaidUntil("alice");
  ASSERT_GT(alice_paid, 0);
  const uint64_t first = store_->Cursor({kNetwork, kPayTo}).value()->next_height - 1;
  ledger_->blocks.back().hash = Hash('x');
  ledger_->AddBlock({Pay(kRefB, 100)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  ASSERT_FALSE(watcher_->Available(kNetwork).available);

  // `pp-node operator payments reread`, the node stopped, then a start.
  ASSERT_TRUE(store_->PutCursor({kNetwork, kPayTo}, relay::PaymentCursor{.next_height = first, .last_hash = {}}));
  SetUp();
  watcher_->ReadOnce();
  EXPECT_TRUE(watcher_->Available(kNetwork).available);
  EXPECT_TRUE(Kept(kRefB).credited_ms);
  EXPECT_EQ(PaidUntil("alice"), alice_paid) << "alice's transfer is read again, not counted again";
  const auto counts = store_->CountQuotes(now_).value();
  EXPECT_EQ(counts.credited, 2);
  EXPECT_EQ(counts.pending, 0);
}

TEST_F(PaymentWatcherTest, AnotherNetworkOrGenesisThanTheCardsStopsIt) {
  Quote(kRefA, "alice", 100);
  ledger_->genesis = Hash('H');
  ledger_->AddBlock({Pay(kRefA, 100)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_FALSE(Kept(kRefA).credited_ms);
  EXPECT_NE(watcher_->Available(kNetwork).reason.find("genesis"), std::string::npos);
  EXPECT_EQ(watcher_->Available(kNetwork).code, Reason::kWrongNetwork);

  ledger_->genesis = ledger_->card_genesis;
  ledger_->network = "pp-other-net";
  watcher_->ReadOnce();
  EXPECT_NE(watcher_->Available(kNetwork).reason.find("pp-other-net"), std::string::npos);

  ledger_->network = kNetwork;
  watcher_->ReadOnce();
  EXPECT_TRUE(watcher_->Available(kNetwork).available);
  EXPECT_TRUE(Kept(kRefA).credited_ms);
}

TEST_F(PaymentWatcherTest, AHistoryInDoubtStopsIt) {
  Quote(kRefA, "alice", 100);
  ledger_->doubt = "equivocation at block 3";
  ledger_->AddBlock({Pay(kRefA, 100)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_FALSE(Kept(kRefA).credited_ms);
  EXPECT_FALSE(watcher_->Available(kNetwork).available);
  EXPECT_EQ(WhyNot(watcher_->StartCursor({kNetwork, kPayTo})).code, Reason::kHistoryInDoubt);
}

TEST_F(PaymentWatcherTest, AStaleTipStopsItUntilAFreshOneIsShown) {
  Quote(kRefA, "alice", 100);
  ledger_->fault = relay::LedgerFault::kStale;
  ledger_->AddBlock({Pay(kRefA, 100)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_FALSE(Kept(kRefA).credited_ms);
  EXPECT_FALSE(watcher_->Available(kNetwork).available) << "at once, not after three reads";
  EXPECT_EQ(watcher_->Available(kNetwork).code, Reason::kLedgerUnreachable);
  EXPECT_EQ(WhyNot(watcher_->StartCursor({kNetwork, kPayTo})).code, Reason::kLedgerUnreachable);

  ledger_->fault.reset();
  watcher_->ReadOnce();
  EXPECT_TRUE(watcher_->Available(kNetwork).available);
  EXPECT_TRUE(Kept(kRefA).credited_ms);
}

TEST_F(PaymentWatcherTest, ReadingALongRunNeitherFailsNorStopsAndCountsOnceDone) {
  Quote(kRefA, "alice", 100);
  ledger_->AddBlock({Pay(kRefA, 100)});
  ledger_->FinalizeAll();
  ledger_->fault = relay::LedgerFault::kCatchingUp;
  for (int i = 0; i < relay::PaymentWatcher::kFailuresBeforeUnavailable + 2; ++i) {
    watcher_->ReadOnce();
  }
  EXPECT_TRUE(watcher_->Available(kNetwork).available) << "a part read each pass is no failure";
  EXPECT_FALSE(Kept(kRefA).credited_ms);
  EXPECT_EQ(WhyNot(watcher_->StartCursor({kNetwork, kPayTo})).code, Reason::kLedgerUnreachable)
      << "a new quote waits: the relay says to try again shortly";

  ledger_->fault.reset();
  watcher_->ReadOnce();
  EXPECT_TRUE(Kept(kRefA).credited_ms);
}

TEST_F(PaymentWatcherTest, AQuoteReadsNoTransfers) {
  ledger_->AddBlock({Pay(kRefA, 100)});
  ledger_->FinalizeAll();
  const int pages = ledger_->pages;
  const int glances = ledger_->glances;
  Quote(kRefA, "alice", 100);
  EXPECT_EQ(ledger_->pages, pages) << "its cursor is the final block's, from what is held";
  EXPECT_EQ(ledger_->glances, glances + 1);
  EXPECT_EQ(store_->Cursor({kNetwork, kPayTo}).value()->next_height, 2u);
  EXPECT_EQ(store_->Cursor({kNetwork, kPayTo}).value()->last_hash, ledger_->blocks[1].hash);
}

TEST_F(PaymentWatcherTest, AQuoteRefusedWhileTheLedgerCatchesUpHasThePassesReadIt) {
  ledger_->fault = relay::LedgerFault::kCatchingUp;
  // Nobody asks again for five minutes: the passes don't read it.
  WhyNot(watcher_->StartCursor({kNetwork, kPayTo}));
  now_ += relay::PaymentWatcher::kWantedMs + 1;
  int reads = ledger_->reads;
  watcher_->ReadOnce();
  EXPECT_EQ(ledger_->reads, reads);

  const int glances = ledger_->glances;
  const auto refused = WhyNot(watcher_->StartCursor({kNetwork, kPayTo}));
  EXPECT_EQ(refused.code, Reason::kLedgerUnreachable);
  EXPECT_NE(refused.reason.find("try again shortly"), std::string::npos) << refused.reason;
  EXPECT_EQ(ledger_->glances, glances + 1) << "a quote glances; it doesn't read a long run";

  // Nothing is open, yet the passes read the network on while it catches up, and stop once it is read.
  reads = ledger_->reads;
  watcher_->ReadOnce();
  EXPECT_GT(ledger_->reads, reads);
  reads = ledger_->reads;
  watcher_->ReadOnce();
  EXPECT_GT(ledger_->reads, reads);
  ledger_->fault.reset();
  watcher_->ReadOnce();
  reads = ledger_->reads;
  watcher_->ReadOnce();
  EXPECT_EQ(ledger_->reads, reads) << "read up: nothing open, nothing read";
  Quote(kRefA, "alice", 100); // the payer's next try
}

TEST_F(PaymentWatcherTest, ARefusalThatRepeatsKeepsItUnavailableAndSaysWhy) {
  Quote(kRefA, "alice", 100);
  ledger_->fail = true;
  for (int i = 0; i < 20; ++i) {
    watcher_->ReadOnce();
  }
  const auto now = watcher_->Available(kNetwork);
  EXPECT_FALSE(now.available);
  EXPECT_EQ(now.code, Reason::kLedgerUnreachable);
  EXPECT_NE(now.reason.find("connection refused"), std::string::npos);
  EXPECT_EQ(WhyNot(watcher_->StartCursor({kNetwork, kPayTo})).code, Reason::kLedgerUnreachable);
  EXPECT_EQ(watcher_->CheckPayTo({kNetwork, kPayTo}).code, Reason::kLedgerUnreachable);
}

TEST_F(PaymentWatcherTest, WithoutACardOrSettingItCantTakePayment) {
  has_card_ = false;
  const auto now = watcher_->Available(kNetwork);
  EXPECT_FALSE(now.available);
  EXPECT_NE(now.reason.find("no network card"), std::string::npos);
  EXPECT_EQ(now.code, Reason::kNoNetwork);
  EXPECT_EQ(WhyNot(watcher_->StartCursor({kNetwork, kPayTo})).code, Reason::kNoNetwork);
  EXPECT_EQ(watcher_->CheckPayTo({kNetwork, kPayTo}).code, Reason::kNoNetwork);
}

TEST_F(PaymentWatcherTest, AnOffersPayToIsReadOnTheLedger) {
  EXPECT_TRUE(watcher_->CheckPayTo({kNetwork, kPayTo}).available);
  ledger_->missing_account = kPayTo + 1;
  const auto missing = watcher_->CheckPayTo({kNetwork, kPayTo + 1});
  EXPECT_FALSE(missing.available);
  EXPECT_EQ(missing.code, Reason::kNoAccount);
  EXPECT_EQ(WhyNot(watcher_->StartCursor({kNetwork, kPayTo + 1})).code, Reason::kNoAccount);
  ledger_->fail = true;
  EXPECT_EQ(watcher_->CheckPayTo({kNetwork, kPayTo}).code, Reason::kLedgerUnreachable);
}

TEST_F(PaymentWatcherTest, ThreeFailedReadsInARowMakeItUnavailable) {
  Quote(kRefA, "alice", 100);
  ledger_->fail = true;
  watcher_->ReadOnce();
  watcher_->ReadOnce();
  EXPECT_TRUE(watcher_->Available(kNetwork).available);
  watcher_->ReadOnce();
  EXPECT_FALSE(watcher_->Available(kNetwork).available);
  EXPECT_NE(watcher_->Available(kNetwork).reason.find("does not answer"), std::string::npos);
  EXPECT_EQ(watcher_->Available(kNetwork).code, Reason::kLedgerUnreachable);

  ledger_->fail = false;
  ledger_->AddBlock({Pay(kRefA, 100)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_TRUE(watcher_->Available(kNetwork).available);
  EXPECT_TRUE(Kept(kRefA).credited_ms);
}

TEST_F(PaymentWatcherTest, QuotesAndCursorsAreKeptAcrossARestart) {
  Quote(kRefA, "alice", 100);
  ledger_->AddBlock({Pay(kRefA, 30)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  watcher_.reset();
  store_.reset();
  SetUp();
  ledger_->AddBlock({Pay(kRefA, 70)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_EQ(Kept(kRefA).received, 100u);
  EXPECT_TRUE(Kept(kRefA).credited_ms);
  const auto quotes = store_->Quotes("alice").value();
  ASSERT_EQ(quotes.size(), 1u);
  EXPECT_EQ(quotes[0].reference, kRefA);
}

TEST_F(PaymentWatcherTest, TheThreadReadsAtStart) {
  Quote(kRefA, "alice", 100);
  ledger_->AddBlock({Pay(kRefA, 100)});
  ledger_->FinalizeAll();
  watcher_->Start();
  for (int i = 0; i < 200 && !Kept(kRefA).credited_ms; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  watcher_->Stop();
  EXPECT_TRUE(Kept(kRefA).credited_ms);
}

} // namespace
