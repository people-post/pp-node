// The relay's payment watcher on a fake ledger (pp-specs PAYMENT.md § What the relay counts; projects/relay-payment):
// a reference is read for from the final height when its quote is made, final native transfers whose meta is a kept
// reference are counted once and add up, a quote is credited once, and the relay stops taking payment while the
// ledger isn't the network its card names or its history is in doubt.

#include "node/relay/PaymentWatcher.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "node/Names.h"

using namespace ::pp::core;
using namespace pp::node;
namespace fs = std::filesystem;

namespace {

constexpr int64_t kNow = 1796169600000; // 2026-12-02
constexpr int64_t kHour = 60 * 60 * 1000;
constexpr int64_t kDay = 24 * kHour;
constexpr uint64_t kPayTo = 4242;
const std::string kNetwork = "pp-test-net";

std::string Hash(const char c) {
  return std::string(32, c);
}

/** A ledger that answers as pp-ledger's transfers read does, over blocks the test adds. */
class FakeLedger : public relay::PaymentLedger {
public:
  struct Block {
    std::string hash;
    std::vector<std::pair<uint64_t, relay::LedgerTransfer>> to; // (account, transfer)
  };

  FakeLedger() { blocks.push_back(Block{.hash = genesis, .to = {}}); }

  const std::string& NetworkId() const override { return card_network; }
  const std::string& GenesisHash() const override { return card_genesis; }

  Roe<relay::LedgerStatus> Status() override {
    ++reads;
    if (fail) {
      return Error("connection refused");
    }
    return relay::LedgerStatus{.network_id = network, .finalized_height = finalized, .doubt = doubt};
  }

  Roe<relay::LedgerTransfersPage> TransfersTo(const uint64_t account, const uint64_t from,
                                              const std::string& after) override {
    ++reads;
    if (fail) {
      return Error("connection refused");
    }
    relay::LedgerTransfersPage page{.network_id = network, .genesis_hash = genesis, .finalized_height = finalized};
    page.next_height = from;
    if (from > 0) {
      if (from - 1 >= blocks.size()) {
        return Error("block not held");
      }
      if (!after.empty() && after != blocks[from - 1].hash) {
        page.rewound = true;
        return page;
      }
      page.last_hash = blocks[from - 1].hash;
    }
    if (!finalized || from > *finalized) {
      return page;
    }
    const uint64_t end = std::min<uint64_t>(*finalized + 1, from + page_blocks);
    for (uint64_t h = from; h < end; ++h) {
      for (const auto& [to, t] : blocks[h].to) {
        if (to == account) {
          page.transfers.push_back(t);
        }
      }
    }
    page.next_height = end;
    page.last_hash = blocks[end - 1].hash;
    return page;
  }

  /** Adds a block holding `transfers` to `account` (indexes in order); returns its height. */
  uint64_t AddBlock(const std::vector<relay::LedgerTransfer>& transfers = {}, const uint64_t account = kPayTo) {
    const uint64_t height = blocks.size();
    Block b{.hash = Hash(static_cast<char>('a' + height % 26)) + std::to_string(height), .to = {}};
    uint64_t index = 0;
    for (auto t : transfers) {
      t.height = height;
      t.index = index++;
      b.to.emplace_back(account, t);
    }
    blocks.push_back(std::move(b));
    return height;
  }
  void FinalizeAll() { finalized = blocks.size() - 1; }

  std::string card_network = kNetwork;
  std::string card_genesis = Hash('G');
  std::string network = kNetwork;
  std::string genesis = Hash('G');
  std::optional<uint64_t> finalized = 0;
  std::optional<std::string> doubt;
  bool fail = false;
  uint64_t page_blocks = 1000;
  int reads = 0;
  std::vector<Block> blocks;
};

relay::LedgerTransfer Pay(const std::string& reference, const uint64_t amount) {
  return relay::LedgerTransfer{.is_transfer = true, .token_id = 0, .amount = amount, .meta = reference};
}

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
    auto start = watcher_->StartCursor(target);
    EXPECT_TRUE(start) << (start ? "" : start.error().message);
    relay::PaymentQuote q{.reference = reference,
                          .account_id = account,
                          .network = kNetwork,
                          .pay_to = kPayTo,
                          .amount = amount,
                          .periods = periods,
                          .offer_issued_at_ms = kNow - kDay,
                          .created_ms = now_,
                          .expires_at_ms = now_ + lasts};
    EXPECT_TRUE(store_->PutQuote(q, start ? *start : relay::PaymentCursor{}));
    return q;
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
  EXPECT_FALSE(watcher_->StartCursor({kNetwork, kPayTo})) << "no quote while stopped";
}

TEST_F(PaymentWatcherTest, AnotherNetworkOrGenesisThanTheCardsStopsIt) {
  Quote(kRefA, "alice", 100);
  ledger_->genesis = Hash('H');
  ledger_->AddBlock({Pay(kRefA, 100)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_FALSE(Kept(kRefA).credited_ms);
  EXPECT_NE(watcher_->Available(kNetwork).reason.find("genesis"), std::string::npos);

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
  EXPECT_FALSE(watcher_->StartCursor({kNetwork, kPayTo}));
}

TEST_F(PaymentWatcherTest, WithoutACardOrSettingItCantTakePayment) {
  has_card_ = false;
  const auto now = watcher_->Available(kNetwork);
  EXPECT_FALSE(now.available);
  EXPECT_NE(now.reason.find("no network card"), std::string::npos);
  EXPECT_FALSE(watcher_->StartCursor({kNetwork, kPayTo}));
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
