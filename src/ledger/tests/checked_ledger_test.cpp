// The checked ledger on pp-ledger's in-process test chain (projects/relay-payment RP012): it reads a network as a
// wallet does, so a node that serves an invented, altered or missing record, a block that isn't under the tip, a tip
// that doesn't verify, or an old tip gets nothing through; a slow node is skipped, and a stale tip is said.

#include "node/ledger/CheckedLedger.h"

#include "../LedgerSource.h"

#include "ledger/chain/AuthorityTrail.h"
#include "ledger/chain/ClientVerify.h"
#include "ledger/client/Client.h"
#include "ledger/operation/Operation.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/common/Utilities.h"
#include "ledger/test_chain/TestChain.h"

#include "common/AtomicFileWrite.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "node/Names.h"

using namespace ::pp::core;
using namespace pp::node;

namespace {

using LClient = ::pp::ledger::Client;
using LLedger = ::pp::ledger::Ledger;
using ledger::CheckedLedger;
using ledger::CheckFault;
using ledger::FaultOf;
using ::pp::ledger::TestChain;
namespace op = ::pp::ledger::operation;

/** What CheckedLedger keeps across starts, version 1 (its own format): a test writes one by hand. */
struct KeptFile {
  uint32_t version = 1;
  LLedger::Record certificate;
  std::string generation_tip;

  template <typename Archive>
  void serialize(Archive& ar) {
    ar & version & certificate & generation_tip;
  }
};

/** A node that answers as the chain does, except where a test makes it lie. */
class Node : public ledger::LedgerSource {
public:
  Node(std::string name, TestChain& chain) : name_(std::move(name)) { client_.setTransport(chain.transport()); }

  const std::string& Name() const override { return name_; }

  Roe<LClient::BeaconState> BeaconState() override {
    if (down) {
      return Error("connection refused");
    }
    auto state = client_.fetchBeaconState();
    if (!state) {
      return Error(state.error().message);
    }
    if (held_state) {
      return *held_state;
    }
    LClient::BeaconState out = state.value();
    if (alter_state) {
      alter_state(out);
    }
    return out;
  }
  Roe<LLedger::ChainNode> Block(const uint64_t id) override {
    if (on_block) {
      on_block();
    }
    if (down) {
      return Error("connection refused");
    }
    ++blocks_read;
    auto block = client_.fetchBlock(id);
    if (!block) {
      return Error(block.error().message);
    }
    LLedger::ChainNode out = block.value();
    if (alter_block) {
      alter_block(out);
    }
    return out;
  }
  Roe<LClient::AuthorityProof> AuthorityProof(const uint64_t up_to) override {
    if (down) {
      return Error("connection refused");
    }
    auto proof = client_.fetchAuthorityProof(proof_cap ? std::min(up_to, *proof_cap) : up_to);
    if (!proof) {
      return Error(proof.error().message);
    }
    return proof.value();
  }
  Roe<LClient::AccountProof> AccountProof(const uint64_t account) override {
    if (down) {
      return Error("connection refused");
    }
    if (held_proof) {
      return *held_proof;
    }
    auto proof = client_.fetchAccountProof(account);
    if (!proof) {
      return Error(proof.error().message);
    }
    LClient::AccountProof out = proof.value();
    if (alter_account) {
      alter_account(out);
    }
    return out;
  }

  /** Shows this state (an old tip) instead of the chain's. */
  void HoldState() { held_state = client_.fetchBeaconState().value(); }
  /** Proves `account` as it is now (at today's tip) from here on. */
  void HoldProof(const uint64_t account) { held_proof = client_.fetchAccountProof(account).value(); }

  bool down = false;
  std::optional<LClient::BeaconState> held_state;
  std::optional<LClient::AccountProof> held_proof;
  std::function<void(LClient::BeaconState&)> alter_state;
  std::function<void(LLedger::ChainNode&)> alter_block;
  std::function<void(LClient::AccountProof&)> alter_account;
  /** Proves the authority up to this block at most: a proof that leaves out a later certificate. */
  std::optional<uint64_t> proof_cap;
  int blocks_read = 0;
  /** Runs before each block is served: a test holds a read here. */
  std::function<void()> on_block;

private:
  std::string name_;
  LClient client_;
};

class CheckedLedgerTest : public ::testing::Test {
protected:
  void SetUp() override {
    TestChain::Options options;
    options.programsOn = false;
    options.slotsPerEpoch = 40; // a heartbeat about every 5 minutes (pp-ledger FN011)
    auto made = TestChain::create(options);
    ASSERT_TRUE(made) << made.error().message;
    chain_ = std::move(made.value());
    payer_ = chain_->accounts().at(0);
    pay_to_ = chain_->accounts().at(1).id;
  }

  void TearDown() override {
    ledger_.reset();
    if (!kept_dir_.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(kept_dir_, ec);
    }
  }

  /**
   * From here on, ledgers keep the highest certificate and the lowest tip of its generation in a file of their own
   * (CheckedLedger::KeepingAt).
   */
  void Keep() {
    kept_dir_ = (std::filesystem::temp_directory_path() /
                 ("pp-node-kept-" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "-" +
                  ::testing::UnitTest::GetInstance()->current_test_info()->name()))
                    .string();
    std::filesystem::create_directories(kept_dir_);
    kept_ = kept_dir_ + "/certificate.kept";
  }

  std::string KeptBytes() const {
    std::ifstream in(kept_, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  }

  /** A ledger over `count` nodes: `a`, `b`, `c`. */
  void Open(const size_t count = 1, const size_t blocks_per_call = 2000, const size_t max_meta = 64) {
    std::vector<std::unique_ptr<ledger::LedgerSource>> nodes;
    auto first = std::make_unique<Node>("node-a", *chain_);
    a_ = first.get();
    nodes.push_back(std::move(first));
    if (count > 1) {
      auto second = std::make_unique<Node>("node-b", *chain_);
      b_ = second.get();
      nodes.push_back(std::move(second));
    }
    if (count > 2) {
      auto third = std::make_unique<Node>("node-c", *chain_);
      c_ = third.get();
      nodes.push_back(std::move(third));
    }
    CheckedLedger::Options options{.network_id = chain_->networkId(),
                                   .genesis_hash = chain_->genesisHash(),
                                   .clock_s = [this] { return chain_->now() + skew_s_; },
                                   .blocks_per_call = blocks_per_call,
                                   .glance_time = glance_time_,
                                   .max_meta = max_meta};
    if (!kept_.empty()) {
      options = CheckedLedger::KeepingAt(kept_, std::move(options));
    }
    ledger_ = CheckedLedger::OpenOn(std::move(nodes), std::move(options));
  }

  /** A payment to pay_to with `meta`, sealed in the next block; its height. */
  uint64_t Pay(const uint64_t amount, const std::string& meta) {
    op::Common common;
    common.networkId = chain_->networkId();
    common.genesisHash = chain_->genesisHash();
    common.signers.account = payer_.id;
    common.signers.publicKeys = {payer_.publicKey};
    common.window = op::windowFrom(chain_->now(), 600);
    common.createdAt = chain_->now();
    auto built = op::transfer(common, pay_to_, amount, 10'000, 0, meta);
    EXPECT_TRUE(built && op::sign(built.value(), payer_.privateKey));
    auto record = op::signedRecord(built.value());
    EXPECT_TRUE(record);
    LClient client;
    client.setTransport(chain_->transport());
    EXPECT_TRUE(client.submitTransaction(record.value(), std::chrono::seconds(5)));
    auto block = chain_->step();
    EXPECT_TRUE(block) << (block ? "" : block.error().message);
    return block ? block.value().block.index : 0;
  }

  /** Every block so far final, and a block sealed past that, so a tip shows it. */
  void SettleAll() {
    ASSERT_TRUE(chain_->finalize());
    ASSERT_TRUE(chain_->advance(7));
    Pay(1, "later");
  }

  Roe<ledger::CheckedStatus> FollowUntilDone() {
    for (int i = 0; i < 1000; ++i) {
      auto status = ledger_->Follow();
      if (status || FaultOf(status.error()) != CheckFault::kCatchingUp) {
        return status;
      }
    }
    return Error("never caught up");
  }

  Roe<ledger::ChainTransfersPage> ReadUntilDone(const uint64_t from, const std::string& after, const bool tip) {
    for (int i = 0; i < 1000; ++i) {
      auto page = ledger_->TransfersTo(pay_to_, from, after, tip);
      if (page || FaultOf(page.error()) != CheckFault::kCatchingUp) {
        return page;
      }
    }
    return Error("never caught up");
  }

  static std::vector<std::string> Metas(const ledger::ChainTransfersPage& page) {
    std::vector<std::string> out;
    for (const auto& t : page.transfers) {
      if (t.is_transfer) {
        out.push_back(t.meta);
      }
    }
    return out;
  }

  std::unique_ptr<TestChain> chain_;
  TestChain::Account payer_;
  uint64_t pay_to_ = 0;
  int64_t skew_s_ = 0;
  Node* a_ = nullptr;
  Node* b_ = nullptr;
  Node* c_ = nullptr;
  std::chrono::milliseconds glance_time_{1000};
  std::string kept_dir_;
  std::string kept_;
  std::unique_ptr<CheckedLedger> ledger_;
};

TEST_F(CheckedLedgerTest, ATransferIsSeenUnderTheTipThenCountedOnceATipShowsItFinal) {
  Open();
  auto start = FollowUntilDone();
  ASSERT_TRUE(start) << start.error().message;
  EXPECT_FALSE(start->final_height) << "a new chain: nothing final for an hour";
  const uint64_t from = 1; // a reference's cursor: past block 0
  auto first = ledger_->TransfersTo(pay_to_, from, "", false);
  ASSERT_TRUE(first) << first.error().message;
  const std::string after = first->last_hash;
  EXPECT_EQ(after, chain_->genesisHash());

  const uint64_t paid = Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  auto final_only = ledger_->TransfersTo(pay_to_, from, after, false);
  ASSERT_TRUE(final_only) << final_only.error().message;
  EXPECT_TRUE(Metas(*final_only).empty()) << "not final yet";
  auto tail = ledger_->TransfersTo(pay_to_, from, after, true);
  ASSERT_TRUE(tail) << tail.error().message;
  ASSERT_EQ(Metas(*tail), std::vector<std::string>{"ref-1"});
  EXPECT_EQ(tail->transfers.back().height, paid);
  EXPECT_GT(tail->transfers.back().final_at, 0);
  EXPECT_EQ(tail->transfers.back().amount, 500u);

  SettleAll();
  auto settled = FollowUntilDone();
  ASSERT_TRUE(settled) << settled.error().message;
  ASSERT_TRUE(settled->final_height);
  EXPECT_GE(*settled->final_height, paid);
  auto counted = ledger_->TransfersTo(pay_to_, from, after, false);
  ASSERT_TRUE(counted) << counted.error().message;
  EXPECT_EQ(Metas(*counted), std::vector<std::string>{"ref-1"});
  EXPECT_EQ(counted->next_height, *settled->final_height + 1);
  EXPECT_EQ(counted->network_id, chain_->networkId());
  EXPECT_EQ(counted->genesis_hash, chain_->genesisHash());
}

TEST_F(CheckedLedgerTest, ABlockWithAnInventedAlteredOrMissingRecordGetsNothingThrough) {
  const uint64_t paid = Pay(500, "ref-1");
  SettleAll();
  for (const auto& [what, lie] : std::vector<std::pair<std::string, std::function<void(LLedger::ChainNode&)>>>{
           {"altered", [](LLedger::ChainNode& b) { b.block.records.back().data.back() ^= 1; }},
           {"missing", [](LLedger::ChainNode& b) { b.block.records.pop_back(); }},
           {"invented", [](LLedger::ChainNode& b) { b.block.records.push_back(b.block.records.back()); }},
           {"rehashed", [](LLedger::ChainNode& b) { b.block.txRoot = std::string(32, 'x'); }}}) {
    Open();
    a_->alter_block = [paid, lie](LLedger::ChainNode& b) {
      if (b.block.index == paid) {
        lie(b);
      }
    };
    auto read = FollowUntilDone();
    ASSERT_FALSE(read) << what;
    EXPECT_EQ(FaultOf(read.error()), CheckFault::kUnreachable) << what << ": " << read.error().message;
    EXPECT_FALSE(ledger_->LastStatus()) << what << ": nothing held from that node";
  }
}

TEST_F(CheckedLedgerTest, ALyingNodeGivesWayToTheNextAndTheTrueRecordsCount) {
  const uint64_t paid = Pay(500, "ref-1");
  SettleAll();
  Open(2);
  a_->alter_block = [paid](LLedger::ChainNode& b) {
    if (b.block.index == paid) {
      b.block.records.pop_back();
    }
  };
  auto lied = FollowUntilDone();
  ASSERT_FALSE(lied);
  auto read = FollowUntilDone();
  ASSERT_TRUE(read) << read.error().message;
  auto page = ReadUntilDone(paid, "", false);
  ASSERT_TRUE(page) << page.error().message;
  EXPECT_EQ(Metas(*page), std::vector<std::string>{"ref-1"});
}

TEST_F(CheckedLedgerTest, ATipThatDoesNotVerifyOrAnotherNetworkIsRefused) {
  Pay(500, "ref-1");
  Open();
  a_->alter_state = [](LClient::BeaconState& s) { s.signedTip->signature.back() ^= 1; };
  auto forged = FollowUntilDone();
  ASSERT_FALSE(forged);
  EXPECT_EQ(FaultOf(forged.error()), CheckFault::kUnreachable) << forged.error().message;

  a_->alter_state = [](LClient::BeaconState& s) { s.signedTip->blockHash = std::string(32, 'z'); };
  auto moved = FollowUntilDone();
  ASSERT_FALSE(moved);
  EXPECT_EQ(FaultOf(moved.error()), CheckFault::kUnreachable) << moved.error().message;

  a_->alter_state = [](LClient::BeaconState& s) { s.networkId = "another"; };
  auto other = FollowUntilDone();
  ASSERT_FALSE(other);
  EXPECT_EQ(FaultOf(other.error()), CheckFault::kWrongNetwork) << other.error().message;
}

TEST_F(CheckedLedgerTest, AnotherBlockZeroThanTheCardsIsTheWrongNetwork) {
  std::vector<std::unique_ptr<ledger::LedgerSource>> nodes;
  nodes.push_back(std::make_unique<Node>("node-a", *chain_));
  ledger_ = CheckedLedger::OpenOn(std::move(nodes), CheckedLedger::Options{.network_id = chain_->networkId(),
                                                                           .genesis_hash = std::string(32, 'g')});
  auto read = ledger_->Follow();
  ASSERT_FALSE(read);
  EXPECT_EQ(FaultOf(read.error()), CheckFault::kWrongNetwork) << read.error().message;
}

TEST_F(CheckedLedgerTest, AHiddenNewerTipShowsAsStaleAndAFreshOneEndsIt) {
  Open();
  ASSERT_TRUE(FollowUntilDone());
  a_->HoldState(); // the node keeps showing this tip
  const auto heartbeat = ledger_->LastStatus()->heartbeat_s;
  ASSERT_GT(heartbeat, 0u);
  ASSERT_LE(heartbeat, 3600u);
  ASSERT_TRUE(chain_->advance(heartbeat + CheckedLedger::kStaleMarginS + 60));
  Pay(500, "ref-1");
  auto stale = FollowUntilDone();
  ASSERT_FALSE(stale);
  EXPECT_EQ(FaultOf(stale.error()), CheckFault::kStale) << stale.error().message;
  EXPECT_GT(ledger_->LastStatus()->tip_age_s, static_cast<int64_t>(heartbeat));

  a_->held_state.reset();
  auto fresh = FollowUntilDone();
  ASSERT_TRUE(fresh) << fresh.error().message;
  EXPECT_LT(fresh->tip_age_s, static_cast<int64_t>(heartbeat));
}

TEST_F(CheckedLedgerTest, ANodeFarBehindIsSkippedAndCounted) {
  Open(2);
  a_->HoldState();
  ASSERT_TRUE(chain_->advance(7 * (CheckedLedger::kBehindSlots + 5)));
  Pay(500, "ref-1");
  auto read = FollowUntilDone();
  ASSERT_TRUE(read) << read.error().message;
  EXPECT_EQ(read->behind_total, 1u);
  auto tail = ReadUntilDone(1, "", true);
  ASSERT_TRUE(tail) << tail.error().message;
  EXPECT_EQ(Metas(*tail), std::vector<std::string>{"ref-1"}) << "read from the node that is not behind";
}

TEST_F(CheckedLedgerTest, ALongRunIsReadInPartsAndARewoundCursorIsSaid) {
  std::vector<uint64_t> paid;
  for (int i = 0; i < 6; ++i) {
    paid.push_back(Pay(100 + i, "ref-" + std::to_string(i)));
    ASSERT_TRUE(chain_->advance(7));
  }
  SettleAll();
  Open(1, /*blocks_per_call=*/2);
  auto first = ledger_->Follow();
  ASSERT_FALSE(first);
  EXPECT_EQ(FaultOf(first.error()), CheckFault::kCatchingUp) << first.error().message;
  auto read = FollowUntilDone();
  ASSERT_TRUE(read) << read.error().message;
  auto page = ReadUntilDone(paid.front(), "", false);
  ASSERT_TRUE(page) << page.error().message;
  EXPECT_EQ(Metas(*page).size(), 6u);

  auto rewound = ReadUntilDone(paid.front(), std::string(32, 'r'), false);
  ASSERT_TRUE(rewound) << rewound.error().message;
  EXPECT_TRUE(rewound->rewound);
  EXPECT_TRUE(rewound->transfers.empty());
}

TEST_F(CheckedLedgerTest, AfterAStopOfDaysItCatchesUpAndCountsWhatWasPaidMeanwhile) {
  Open(1, /*blocks_per_call=*/200);
  auto start = FollowUntilDone();
  ASSERT_TRUE(start) << start.error().message;
  const uint64_t from = 1;
  auto first = ledger_->TransfersTo(pay_to_, from, "", false);
  ASSERT_TRUE(first) << first.error().message;

  a_->down = true; // the node, or the relay's reach to it, is gone for three days
  const uint64_t paid = Pay(500, "ref-1");
  ASSERT_TRUE(chain_->advance(3 * 24 * 3600));
  auto gone = ledger_->Follow();
  ASSERT_FALSE(gone);
  EXPECT_EQ(FaultOf(gone.error()), CheckFault::kUnreachable);

  a_->down = false;
  Pay(1, "after");
  auto back = FollowUntilDone();
  ASSERT_TRUE(back) << back.error().message;
  ASSERT_TRUE(back->final_height);
  EXPECT_GT(*back->final_height, paid);
  auto page = ReadUntilDone(from, first->last_hash, false);
  ASSERT_TRUE(page) << page.error().message;
  EXPECT_FALSE(page->rewound);
  EXPECT_EQ(Metas(*page), std::vector<std::string>{"ref-1"});
}

TEST_F(CheckedLedgerTest, AnAccountFirstAskedForIsScannedInTheHeldBlocks) {
  Open();
  auto start = FollowUntilDone();
  ASSERT_TRUE(start);
  const uint64_t paid = Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  // pay_to was never asked for before the block arrived: its transfers are read from the held block on first ask.
  auto tail = ReadUntilDone(1, "", true);
  ASSERT_TRUE(tail) << tail.error().message;
  ASSERT_EQ(Metas(*tail), std::vector<std::string>{"ref-1"});
  EXPECT_EQ(tail->transfers.back().height, paid);
  EXPECT_FALSE(tail->transfers.front().is_transfer) << "the record that opened the account comes first";
}

} // namespace

namespace {

TEST_F(CheckedLedgerTest, AnAccountIsReadByAProofAgainstACheckedBlock) {
  Open();
  auto exists = ledger_->AccountExists(pay_to_);
  ASSERT_TRUE(exists) << exists.error().message;
  EXPECT_TRUE(*exists);
  auto missing = ledger_->AccountExists(pay_to_ + 1000);
  ASSERT_TRUE(missing) << missing.error().message;
  EXPECT_FALSE(*missing);
}

TEST_F(CheckedLedgerTest, AProofThatDoesNotCheckCountsAsNoAnswerAndTheNextNodeIsAsked) {
  Open(2);
  a_->alter_account = [](LClient::AccountProof& p) { p.present = !p.present; }; // says it is not there
  auto exists = ledger_->AccountExists(pay_to_);
  ASSERT_TRUE(exists) << exists.error().message;
  EXPECT_TRUE(*exists) << "the next node's proof checks";

  b_->alter_account = a_->alter_account;
  auto none = ledger_->AccountExists(pay_to_);
  ASSERT_FALSE(none);
  EXPECT_EQ(FaultOf(none.error()), CheckFault::kUnreachable) << none.error().message;

  a_->alter_account = [](LClient::AccountProof& p) { p.blockId += 1000; };             // a block not checked here
  b_->alter_account = [this](LClient::AccountProof& p) { p.accountId = pay_to_ + 1; }; // another account's
  auto other = ledger_->AccountExists(pay_to_);
  ASSERT_FALSE(other);
  EXPECT_EQ(FaultOf(other.error()), CheckFault::kUnreachable) << other.error().message;
}

} // namespace

namespace {

TEST_F(CheckedLedgerTest, ACursorFarUnderTheFinalBlockIsReachedWhileTheChainMoves) {
  std::vector<uint64_t> paid;
  for (int i = 0; i < 12; ++i) {
    paid.push_back(Pay(100 + i, "ref-" + std::to_string(i)));
  }
  SettleAll();
  Open(1, /*blocks_per_call=*/2);
  auto start = FollowUntilDone();
  ASSERT_TRUE(start) << start.error().message;
  ASSERT_TRUE(start->final_height);
  ASSERT_GE(*start->final_height, paid.back());
  // A relay restarted with its cursor 10 blocks and more under the final block; a block is sealed between every call.
  const uint64_t from = paid.front();
  std::optional<ledger::ChainTransfersPage> page;
  int calls = 0;
  for (; calls < 200 && !page; ++calls) {
    Pay(1, "meanwhile");
    auto followed = ledger_->Follow();
    ASSERT_TRUE(followed || FaultOf(followed.error()) == CheckFault::kCatchingUp) << followed.error().message;
    auto read = ledger_->TransfersTo(pay_to_, from, "", false);
    if (read) {
      page = std::move(read.value());
    } else {
      ASSERT_EQ(FaultOf(read.error()), CheckFault::kCatchingUp) << read.error().message;
    }
  }
  ASSERT_TRUE(page) << "never reached the cursor in " << calls << " calls";
  std::vector<std::string> metas = Metas(*page);
  ASSERT_GE(metas.size(), 12u);
  EXPECT_EQ(metas.front(), "ref-0");
}

TEST_F(CheckedLedgerTest, QuotesAskedMeanwhileDoNotUndoACursorsCatchUp) {
  std::vector<uint64_t> paid;
  for (int i = 0; i < 12; ++i) {
    paid.push_back(Pay(100 + i, "ref-" + std::to_string(i)));
  }
  SettleAll();
  Open(1, /*blocks_per_call=*/2);
  auto start = FollowUntilDone();
  ASSERT_TRUE(start) << start.error().message;
  ASSERT_TRUE(start->final_height);
  // As before, and between every two cursor reads a quote reads the same account from the final block up, after
  // three Follow calls of its own (each quote checks the account).
  const uint64_t from = paid.front();
  std::optional<ledger::ChainTransfersPage> page;
  int calls = 0;
  for (; calls < 200 && !page; ++calls) {
    Pay(1, "meanwhile");
    auto followed = ledger_->Follow();
    ASSERT_TRUE(followed || FaultOf(followed.error()) == CheckFault::kCatchingUp) << followed.error().message;
    auto read = ledger_->TransfersTo(pay_to_, from, "", false);
    if (read) {
      page = std::move(read.value());
    } else {
      ASSERT_EQ(FaultOf(read.error()), CheckFault::kCatchingUp) << read.error().message;
    }
    for (int q = 0; q < 3; ++q) {
      auto quote_follow = ledger_->Follow();
      ASSERT_TRUE(quote_follow || FaultOf(quote_follow.error()) == CheckFault::kCatchingUp)
          << quote_follow.error().message;
    }
    const auto final_now = ledger_->LastStatus();
    ASSERT_TRUE(final_now && final_now->final_height);
    auto quote = ledger_->TransfersTo(pay_to_, *final_now->final_height + 1, "", false);
    ASSERT_TRUE(quote || FaultOf(quote.error()) == CheckFault::kCatchingUp) << quote.error().message;
  }
  ASSERT_TRUE(page) << "never reached the cursor in " << calls << " calls";
  std::vector<std::string> metas = Metas(*page);
  ASSERT_GE(metas.size(), 12u);
  EXPECT_EQ(metas.front(), "ref-0");
}

TEST_F(CheckedLedgerTest, AProofAtABlockFarUnderTheTipIsRefusedAndTheNextNodeAsked) {
  Open(2);
  a_->HoldProof(pay_to_ + 1000); // "absent", proven at today's tip
  ASSERT_TRUE(chain_->advance(7 * (CheckedLedger::kBehindSlots + 5)));
  Pay(1, "later");
  auto exists = ledger_->AccountExists(pay_to_ + 1000);
  ASSERT_TRUE(exists) << exists.error().message;
  EXPECT_FALSE(*exists) << "node-b's fresh proof";

  b_->held_proof = a_->held_proof;
  auto old = ledger_->AccountExists(pay_to_ + 1000);
  ASSERT_FALSE(old) << "a proof " << CheckedLedger::kBehindSlots << " slots under the tip is no answer";
  EXPECT_EQ(FaultOf(old.error()), CheckFault::kUnreachable);
  EXPECT_NE(old.error().message.find("slots under the checked tip"), std::string::npos) << old.error().message;
}

TEST_F(CheckedLedgerTest, ALongMetaIsNotHeld) {
  const std::string long_meta(65, 'm');
  Pay(500, long_meta);
  Pay(501, "short");
  Open(1, 2000, /*max_meta=*/64);
  ASSERT_TRUE(FollowUntilDone());
  auto tail = ReadUntilDone(1, "", true);
  ASSERT_TRUE(tail) << tail.error().message;
  EXPECT_EQ(Metas(*tail), (std::vector<std::string>{"", "short"})) << "a meta over the bound is never a reference";
}

TEST_F(CheckedLedgerTest, TwoNodesThatStoppedGiveWayToAThirdThatMovesOn) {
  Open(3);
  ASSERT_TRUE(FollowUntilDone());
  a_->HoldState();
  b_->HoldState();
  const uint64_t paid = Pay(500, "ref-1");
  std::optional<uint64_t> tip;
  for (int i = 0; i < 4 && tip != paid; ++i) {
    auto followed = FollowUntilDone();
    ASSERT_TRUE(followed) << followed.error().message;
    tip = followed->tip_height;
  }
  EXPECT_EQ(tip, paid) << "node-c, the third, is asked";
}

TEST_F(CheckedLedgerTest, TheFinalBlockIsTheOnePpLedgersFinalUnderTipGives) {
  Open();
  LClient client;
  client.setTransport(chain_->transport());
  const auto check = [&](const std::string& when) {
    auto followed = FollowUntilDone();
    ASSERT_TRUE(followed) << when << ": " << followed.error().message;
    auto state = client.fetchBeaconState();
    ASSERT_TRUE(state && state.value().signedTip) << when;
    const auto& tip = *state.value().signedTip;
    ASSERT_EQ(tip.height, followed->tip_height) << when;
    std::vector<LLedger::ChainNode> blocks;
    for (uint64_t h = tip.height + 1; h-- > 0;) {
      blocks.push_back(client.fetchBlock(h).value());
    }
    auto proof = client.fetchAuthorityProof(tip.height);
    ASSERT_TRUE(proof) << when;
    auto trail = ::pp::ledger::verify::authorityAt(blocks.back(), chain_->genesisHash(), proof.value(), tip.height,
                                                   blocks.front().block.epoch);
    ASSERT_TRUE(trail) << when << ": " << trail.error().message;
    auto final = ::pp::ledger::verify::finalUnderTip(trail.value(), tip, blocks);
    ASSERT_TRUE(final) << when << ": " << final.error().message;
    ASSERT_EQ(followed->final_height.has_value(), final.value().has_value()) << when;
    if (final.value()) {
      EXPECT_EQ(*followed->final_height, final.value()->height) << when;
    }
  };
  check("a new chain");
  Pay(1, "early");
  ASSERT_TRUE(chain_->advance(1800));
  Pay(2, "middle");
  ASSERT_TRUE(chain_->advance(1900));
  Pay(3, "late");
  check("some blocks final, some not");
  SettleAll();
  check("all final");
}

TEST_F(CheckedLedgerTest, AGlanceWaitsAtMostItsTimeBehindARead) {
  glance_time_ = std::chrono::milliseconds(200);
  Open();
  std::atomic<bool> held{false};
  std::atomic<bool> release{false};
  a_->on_block = [&] {
    held = true;
    while (!release) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  };
  std::thread read([&] { (void)ledger_->Follow(); });
  while (!held) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  const auto t0 = std::chrono::steady_clock::now();
  auto glance = ledger_->Glance();
  auto exists = ledger_->AccountExists(pay_to_);
  auto cursor = ledger_->CursorAt(1);
  const auto waited = std::chrono::steady_clock::now() - t0;
  release = true;
  read.join();
  ASSERT_FALSE(glance);
  ASSERT_FALSE(exists);
  ASSERT_FALSE(cursor);
  EXPECT_EQ(FaultOf(glance.error()), CheckFault::kCatchingUp) << glance.error().message;
  EXPECT_EQ(FaultOf(exists.error()), CheckFault::kCatchingUp) << exists.error().message;
  EXPECT_EQ(FaultOf(cursor.error()), CheckFault::kCatchingUp) << cursor.error().message;
  EXPECT_LT(waited, std::chrono::seconds(3)) << "none waits out the read";
}

TEST_F(CheckedLedgerTest, AQuotesCursorIsTheFinalBlocksFromWhatIsHeldAndAPassReadsOnFromIt) {
  Pay(100, "before");
  SettleAll();
  Open();
  auto start = FollowUntilDone();
  ASSERT_TRUE(start) << start.error().message;
  ASSERT_TRUE(start->final_height);
  const uint64_t final_height = *start->final_height;
  const int read = a_->blocks_read;
  auto cursor = ledger_->CursorAt(final_height + 1);
  ASSERT_TRUE(cursor) << cursor.error().message;
  EXPECT_EQ(a_->blocks_read, read) << "no block fetched";
  EXPECT_TRUE(cursor->transfers.empty());
  EXPECT_EQ(cursor->next_height, final_height + 1);
  LClient client;
  client.setTransport(chain_->transport());
  EXPECT_EQ(cursor->last_hash, client.fetchBlock(final_height).value().hash);

  // Two settlements later the cursor's block is under what the reader keeps: the pass reads down to it again.
  Pay(200, "after");
  SettleAll();
  ASSERT_TRUE(FollowUntilDone());
  Pay(300, "later still");
  SettleAll();
  ASSERT_TRUE(FollowUntilDone());
  auto page = ReadUntilDone(cursor->next_height, cursor->last_hash, false);
  ASSERT_TRUE(page) << page.error().message;
  EXPECT_FALSE(page->rewound);
  std::vector<std::string> metas = Metas(*page);
  EXPECT_NE(std::find(metas.begin(), metas.end(), "after"), metas.end());
  EXPECT_EQ(std::find(metas.begin(), metas.end(), "before"), metas.end());
}

TEST_F(CheckedLedgerTest, AShortRunIsReadByAGlanceAndALongOneIsLeftToFollow) {
  Open(1, /*blocks_per_call=*/4);
  ASSERT_TRUE(FollowUntilDone());
  const uint64_t paid = Pay(1, "one");
  auto glance = ledger_->Glance();
  ASSERT_TRUE(glance) << glance.error().message;
  EXPECT_EQ(glance->tip_height, paid);

  uint64_t last = 0;
  for (int i = 0; i < 12; ++i) {
    last = Pay(1, "many");
  }
  auto part = ledger_->Glance();
  ASSERT_FALSE(part);
  EXPECT_EQ(FaultOf(part.error()), CheckFault::kCatchingUp);
  const int read = a_->blocks_read;
  auto exists = ledger_->AccountExists(pay_to_);
  ASSERT_FALSE(exists) << "an account isn't read while a walk is under way";
  EXPECT_EQ(FaultOf(exists.error()), CheckFault::kCatchingUp);
  EXPECT_EQ(a_->blocks_read, read);
  auto done = FollowUntilDone();
  ASSERT_TRUE(done) << done.error().message;
  EXPECT_EQ(done->tip_height, last);
}

TEST_F(CheckedLedgerTest, AnAccountAskedForTheFirstTimeHasEachBlockFetchedOnce) {
  for (int i = 0; i < 20; ++i) {
    Pay(100 + i, "ref-" + std::to_string(i));
  }
  SettleAll();
  Open();
  auto start = FollowUntilDone();
  ASSERT_TRUE(start) << start.error().message;
  const int before = a_->blocks_read;
  auto page = ReadUntilDone(1, "", false);
  ASSERT_TRUE(page) << page.error().message;
  EXPECT_EQ(Metas(*page).size(), 20u);
  EXPECT_LE(a_->blocks_read - before, static_cast<int>(start->tip_height) + 1)
      << "the held blocks and those below, each once";
}

TEST_F(CheckedLedgerTest, TheBeaconsStatementOfTheFinalBlockMatchesTheHeaders) {
  Open();
  auto start = FollowUntilDone();
  ASSERT_TRUE(start) << start.error().message;
  EXPECT_FALSE(start->final_height);
  EXPECT_TRUE(start->final_stated) << "a new chain: the statement names none final, as the headers do";
  Pay(500, "ref-1");
  SettleAll();
  auto settled = FollowUntilDone();
  ASSERT_TRUE(settled) << settled.error().message;
  ASSERT_TRUE(settled->final_height);
  EXPECT_TRUE(settled->final_stated);
  EXPECT_EQ(settled->final_refused_total, 0u);
}

TEST_F(CheckedLedgerTest, AStatementThatDoesNotVerifyIsDroppedAndTheHeadersStand) {
  Pay(500, "ref-1");
  SettleAll();
  Open();
  a_->alter_state = [](LClient::BeaconState& state) {
    if (state.signedFinal && state.signedFinal->hasFinal) {
      state.signedFinal->finalHeight -= 1; // another block than the one the beacon signed
    }
  };
  auto read = FollowUntilDone();
  ASSERT_TRUE(read) << read.error().message;
  ASSERT_TRUE(read->final_height);
  EXPECT_FALSE(read->final_stated);
  EXPECT_EQ(read->final_refused_total, 0u) << "a node's alteration, not the beacon's: not counted against its key";
  auto page = ReadUntilDone(1, "", false);
  ASSERT_TRUE(page) << page.error().message;
  EXPECT_EQ(Metas(*page), std::vector<std::string>{"ref-1"}) << "FN009's final block is taken";
}

TEST_F(CheckedLedgerTest, OnANetworkWithNoHeartbeatNobodyIsAdmittedEarlyAndNoTipIsStale) {
  TestChain::Options options;
  options.programsOn = false;
  options.heartbeatSlots = 0; // and the default epoch: no seed reveal within the day below

  auto made = TestChain::create(options);
  ASSERT_TRUE(made) << made.error().message;
  chain_ = std::move(made.value());
  payer_ = chain_->accounts().at(0);
  pay_to_ = chain_->accounts().at(1).id;
  Open();
  auto start = FollowUntilDone();
  ASSERT_TRUE(start) << start.error().message;
  EXPECT_EQ(start->heartbeat_s, 0u);
  Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  auto tail = ledger_->TransfersTo(pay_to_, 1, "", true);
  ASSERT_FALSE(tail) << "no early admission";
  EXPECT_NE(tail.error().message.find("heartbeat 0"), std::string::npos) << tail.error().message;
  // A day with no block: a quiet network, not a stale tip.
  ASSERT_TRUE(chain_->advance(24 * 3600));
  auto quiet = ledger_->Follow();
  ASSERT_TRUE(quiet) << quiet.error().message;
  EXPECT_GT(quiet->tip_age_s, 3600);
  auto counted = ledger_->TransfersTo(pay_to_, 1, "", false);
  ASSERT_TRUE(counted) << counted.error().message;
}

// A beacon key change committed in a block (pp-ledger BEACON_AUTHORITY § Later generations). A node still holding the
// superseded key serves a proof that stops below the certificate and a higher tip that key signed: under that proof
// alone the tip verifies. Read beside a node that shows the new generation, the old tip loses; in later reads the
// generation this relay verified refuses it. A relay started afresh reads as a fresh wallet does: a rotation's
// certificate, even kept, bounds nothing out of band (DESIGN, open).
TEST_F(CheckedLedgerTest, AKeyChangeInABlockRefusesTheOldKeysHigherTip) {
  Open(2);
  Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  const TestChain::BeaconKey first = chain_->beaconKeys().front();
  auto rotated = chain_->rotateBeacon();
  ASSERT_TRUE(rotated) << rotated.error().message;
  const uint64_t certified = rotated.value().block.index;
  b_->HoldState(); // node-b shows the new key's tip at the certifying block
  const uint64_t forged_at = Pay(1, "after");
  auto forged = chain_->signTip(first, forged_at);
  ASSERT_TRUE(forged) << forged.error().message;
  const auto lie = [tip = forged.value()](LClient::BeaconState& s) {
    s.signedTip = tip;
    s.signedFinal.reset();
    s.certificate.reset();
  };
  a_->alter_state = lie;
  a_->proof_cap = certified - 1;

  auto first_read = FollowUntilDone();
  ASSERT_TRUE(first_read) << first_read.error().message;
  EXPECT_EQ(first_read->tip_height, certified) << "the new generation's tip, not the old key's higher one";

  b_->down = true;
  auto alone = ledger_->Follow();
  ASSERT_FALSE(alone);
  EXPECT_EQ(FaultOf(alone.error()), CheckFault::kUnreachable) << alone.error().message;
  EXPECT_NE(alone.error().message.find("older than 2"), std::string::npos) << alone.error().message;

  Open(1); // a relay started afresh, node-a its only node
  a_->alter_state = lie;
  a_->proof_cap = certified - 1;
  auto fresh = FollowUntilDone();
  ASSERT_TRUE(fresh) << "a fresh start after a rotation, nothing kept (DESIGN, open): " << fresh.error().message;
  EXPECT_EQ(fresh->tip_height, forged_at);
}

// A takeover's certificate, held out of band and shown by one node (BEACON_AUTHORITY § Certificates out of band): the
// beacon goes on signing with the superseded key, and every tip it signs above the cutover is refused, in that read
// and in later reads without that node.
TEST_F(CheckedLedgerTest, ATakeoverCertificateShownByOneNodeBoundsEveryLaterRead) {
  Open(2);
  const uint64_t cutover = Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  auto next = chain_->certifyNextBeacon(cutover);
  ASSERT_TRUE(next) << next.error().message;
  b_->alter_state = [certificate = next.value().certificate](LClient::BeaconState& s) { s.certificate = certificate; };
  Pay(1, "above the cutover");

  auto shown = FollowUntilDone();
  ASSERT_FALSE(shown) << "tip " << shown->tip_height;
  EXPECT_EQ(FaultOf(shown.error()), CheckFault::kUnreachable) << shown.error().message;

  b_->down = true;
  Pay(2, "further above");
  auto later = FollowUntilDone();
  ASSERT_FALSE(later) << "the certificate node-b showed still bounds node-a's tip " << later->tip_height;
  EXPECT_EQ(FaultOf(later.error()), CheckFault::kUnreachable) << later.error().message;
}

// A statement the beacon's own key signed that names another block than the headers show final (FN010; DECISIONS
// RP012, amended): refused, counted, and FN009's block taken, so the block above it isn't counted.
TEST_F(CheckedLedgerTest, AStatementTheKeySignedNamingAnotherBlockIsRefusedAndCounted) {
  Pay(500, "ref-1");
  SettleAll(); // every block final but the one that pays "later"
  const uint64_t not_final = Pay(1, "newest") - 1;
  Open();
  LClient client;
  client.setTransport(chain_->transport());
  auto state = client.fetchBeaconState();
  ASSERT_TRUE(state && state.value().signedTip && state.value().signedFinal);
  auto named = client.fetchBlock(not_final);
  ASSERT_TRUE(named) << named.error().message;
  LClient::SignedFinal wrong = *state.value().signedFinal;
  ASSERT_TRUE(wrong.hasFinal);
  ASSERT_LT(wrong.finalHeight, not_final);
  ASSERT_EQ(state.value().signedTip->height, not_final + 1);
  wrong.finalHeight = not_final; // under the tip, but not final by the headers
  wrong.finalHash = named.value().hash;
  wrong.finalSlot = named.value().block.slot;
  auto signed_wrong = chain_->signFinal(chain_->beaconKeys().back(), wrong);
  ASSERT_TRUE(signed_wrong) << signed_wrong.error().message;
  chain_->serveFinal(signed_wrong.value());

  auto read = FollowUntilDone();
  ASSERT_TRUE(read) << read.error().message;
  ASSERT_TRUE(read->final_height);
  EXPECT_LT(*read->final_height, not_final) << "FN009's block";
  EXPECT_FALSE(read->final_stated);
  EXPECT_GE(read->final_refused_total, 1u);
  auto page = ReadUntilDone(1, "", false);
  ASSERT_TRUE(page) << page.error().message;
  EXPECT_EQ(Metas(*page), std::vector<std::string>{"ref-1"}) << "the block the statement named isn't counted";

  chain_->serveFinal(std::nullopt);
  Pay(1, "next");
  auto own = FollowUntilDone();
  ASSERT_TRUE(own) << own.error().message;
  EXPECT_TRUE(own->final_stated) << "the beacon's own statement again";
}

// A takeover's certificate a node showed is kept across a start (CheckedLedger::KeepingAt): a relay started again,
// with only a node that leaves it out, still refuses the superseded key above the cutover. Without the file it would
// take it, as a fresh wallet does.
TEST_F(CheckedLedgerTest, AKeptTakeoverCertificateBoundsTheReadsAfterAStart) {
  Keep();
  Open(2);
  const uint64_t cutover = Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  EXPECT_TRUE(KeptBytes().empty()) << "generation 1: genesis carries it, nothing to keep";
  auto next = chain_->certifyNextBeacon(cutover);
  ASSERT_TRUE(next) << next.error().message;
  b_->alter_state = [certificate = next.value().certificate](LClient::BeaconState& s) { s.certificate = certificate; };
  Pay(1, "above the cutover");
  ASSERT_FALSE(FollowUntilDone());
  const std::string kept = KeptBytes();
  ASSERT_FALSE(kept.empty()) << "the certificate node-b showed is kept";

  Open(1); // started again: node-a only, which leaves the certificate out
  auto after_start = FollowUntilDone();
  ASSERT_FALSE(after_start) << "tip " << after_start->tip_height;
  EXPECT_EQ(FaultOf(after_start.error()), CheckFault::kUnreachable) << after_start.error().message;
  EXPECT_EQ(KeptBytes(), kept);

  std::filesystem::remove(kept_);
  Open(1);
  auto without = FollowUntilDone();
  ASSERT_TRUE(without) << "without the file, as a fresh wallet: " << without.error().message;
}

// A rotation's certificate, committed in a block, is kept, and after a start it is found again in the nodes' proofs.
TEST_F(CheckedLedgerTest, AKeptRotationCertificateIsFoundAgainAfterAStart) {
  Keep();
  Open();
  Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  ASSERT_TRUE(chain_->rotateBeacon());
  Pay(1, "after");
  ASSERT_TRUE(FollowUntilDone());
  const std::string kept = KeptBytes();
  ASSERT_FALSE(kept.empty());

  Open();
  Pay(2, "after the start");
  auto read = FollowUntilDone();
  ASSERT_TRUE(read) << read.error().message;
  EXPECT_EQ(KeptBytes(), kept) << "found again: not written again";
}

// The kept file is input like any other: one that isn't a certificate, or one whose signatures don't check, is dropped
// and said, and the reads go on. A file never stops the relay reading its ledger.
TEST_F(CheckedLedgerTest, AKeptFileThatDoesNotCheckIsDroppedAndTheReadsGoOn) {
  Keep();
  Pay(500, "ref-1");
  SettleAll();
  {
    std::ofstream out(kept_, std::ios::binary);
    out << "not a record";
  }
  Open();
  auto garbage = FollowUntilDone();
  ASSERT_TRUE(garbage) << garbage.error().message;

  auto next = chain_->certifyNextBeacon(1);
  ASSERT_TRUE(next) << next.error().message;
  LLedger::Record forged = next.value().certificate;
  ASSERT_FALSE(forged.signatures.empty());
  forged.signatures.front().back() ^= 1;
  ASSERT_TRUE(::pp::AtomicFileWrite::Write(kept_, ::pp::ledger::utl::binaryPack(KeptFile{.certificate = forged})));
  Open();
  auto unsigned_kept = FollowUntilDone();
  ASSERT_TRUE(unsigned_kept) << "a certificate whose signatures don't check bounds nothing: "
                             << unsigned_kept.error().message;
  auto page = ReadUntilDone(1, "", false);
  ASSERT_TRUE(page) << page.error().message;
  EXPECT_EQ(Metas(*page), std::vector<std::string>{"ref-1"});

  {
    std::ofstream out(kept_, std::ios::binary);
    out << std::string(CheckedLedger::kKeptMaxBytes + 1, '\0');
  }
  Open();
  auto too_large = FollowUntilDone();
  ASSERT_TRUE(too_large) << "a file larger than a certificate takes isn't read: " << too_large.error().message;
}

// A kept takeover certificate after a rotation (generation 3's): after a start, node-a serves a proof capped below the
// rotation and the retired key's tip, node-b the whole proof and the beacon's tip, unaware of the takeover. Both tips
// above the cutover are refused, then and in the reads after without node-b. (That the kept certificate is tried under
// every node's authority, not only the first's, needs a proof one node's authority can't take it under: an admin set
// changed along the chain, which the test chain can't make yet. DESIGN, open tests.)
TEST_F(CheckedLedgerTest, AKeptTakeoverAfterARotationRefusesTheRetiredAndTheSupersededKeys) {
  Keep();
  Open(2);
  Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  const TestChain::BeaconKey first = chain_->beaconKeys().front();
  auto rotated = chain_->rotateBeacon();
  ASSERT_TRUE(rotated) << rotated.error().message;
  const uint64_t certified = rotated.value().block.index;
  const uint64_t cutover = Pay(1, "cutover");
  ASSERT_TRUE(FollowUntilDone());
  auto next = chain_->certifyNextBeacon(cutover);
  ASSERT_TRUE(next) << next.error().message;
  ASSERT_EQ(next.value().key.generation, 3u);
  b_->alter_state = [certificate = next.value().certificate](LClient::BeaconState& s) { s.certificate = certificate; };
  Pay(2, "above the cutover");
  ASSERT_FALSE(FollowUntilDone());
  const std::string kept = KeptBytes();
  ASSERT_FALSE(kept.empty());

  const uint64_t forged_at = Pay(3, "further above");
  auto forged = chain_->signTip(first, forged_at);
  ASSERT_TRUE(forged) << forged.error().message;
  Open(2); // started again
  a_->alter_state = [tip = forged.value()](LClient::BeaconState& s) {
    s.signedTip = tip;
    s.signedFinal.reset();
    s.certificate.reset();
  };
  a_->proof_cap = certified - 1;
  auto both = FollowUntilDone();
  ASSERT_FALSE(both) << "tip " << both->tip_height;
  EXPECT_EQ(FaultOf(both.error()), CheckFault::kUnreachable) << both.error().message;

  b_->down = true;
  auto alone = FollowUntilDone();
  ASSERT_FALSE(alone) << "tip " << alone->tip_height;
  EXPECT_EQ(KeptBytes(), kept);
}

// After a rotation commits, a node's STATUS still carries that certificate (the latest on chain). A reader holding the
// chain's authority skips it (acceptOutOfBand refuses one at or below the generation in force): no fault, and nothing
// kept again.
TEST_F(CheckedLedgerTest, AStatusCertificateTheChainCommittedIsNoFault) {
  Keep();
  Open(2);
  Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  ASSERT_TRUE(chain_->rotateBeacon());
  Pay(1, "after");
  LClient client;
  client.setTransport(chain_->transport());
  auto state = client.fetchBeaconState();
  ASSERT_TRUE(state) << state.error().message;
  ASSERT_TRUE(state.value().certificate) << "STATUS carries the committed certificate";
  ASSERT_TRUE(state.value().signedTip);
  ASSERT_EQ(state.value().signedTip->generation, 2u);

  auto read = FollowUntilDone();
  ASSERT_TRUE(read) << read.error().message;
  const std::string kept = KeptBytes();
  ASSERT_FALSE(kept.empty());
  Pay(2, "next");
  auto again = FollowUntilDone();
  ASSERT_TRUE(again) << again.error().message;
  EXPECT_EQ(KeptBytes(), kept) << "a higher tip of the generation changes nothing kept";
}

// A rotation's certificate (no cutover) held out of band bounds nothing alone. With a tip of its generation, signed by
// its key, it bounds the generation before from that tip's height (pp-ledger B038): the beacon still signing with the
// old key above it is refused, in that read and the later ones. The lowest tip read is the one kept.
TEST_F(CheckedLedgerTest, ARotationCertificateHeldOutOfBandBoundsTheOldKeyFromTheFirstTipOfItsGeneration) {
  Keep();
  Open(2);
  Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  auto next = chain_->certifyNextBeacon(); // a rotation's: no cutover
  ASSERT_TRUE(next) << next.error().message;
  const LLedger::Record certificate = next.value().certificate;
  const uint64_t at = Pay(1, "first of generation 2");
  b_->alter_state = [certificate](LClient::BeaconState& s) { s.certificate = certificate; };
  Pay(2, "above");
  auto alone = FollowUntilDone();
  ASSERT_TRUE(alone) << "a rotation's certificate alone bounds nothing: " << alone.error().message;

  auto first = chain_->signTip(next.value().key, at);
  ASSERT_TRUE(first) << first.error().message;
  b_->alter_state = [certificate, tip = first.value()](LClient::BeaconState& s) {
    s.certificate = certificate;
    s.generationTip = tip;
  };
  Pay(3, "further above");
  auto bounded = FollowUntilDone();
  ASSERT_FALSE(bounded) << "tip " << bounded->tip_height;
  EXPECT_EQ(FaultOf(bounded.error()), CheckFault::kUnreachable) << bounded.error().message;
  const std::string kept = KeptBytes();
  ASSERT_FALSE(kept.empty());

  auto higher = chain_->signTip(next.value().key, at + 1);
  ASSERT_TRUE(higher) << higher.error().message;
  b_->alter_state = [certificate, tip = higher.value()](LClient::BeaconState& s) {
    s.certificate = certificate;
    s.generationTip = tip;
  };
  ASSERT_FALSE(FollowUntilDone());
  EXPECT_EQ(KeptBytes(), kept) << "the bound only goes down";

  auto lower = chain_->signTip(next.value().key, at - 1);
  ASSERT_TRUE(lower) << lower.error().message;
  b_->alter_state = [certificate, tip = lower.value()](LClient::BeaconState& s) {
    s.certificate = certificate;
    s.generationTip = tip;
  };
  ASSERT_FALSE(FollowUntilDone());
  EXPECT_NE(KeptBytes(), kept) << "a lower tip is kept";

  b_->down = true;
  Pay(4, "with node-a alone");
  auto later = FollowUntilDone();
  ASSERT_FALSE(later) << "the held certificate and tip still bound node-a's tip " << later->tip_height;
  EXPECT_EQ(FaultOf(later.error()), CheckFault::kUnreachable) << later.error().message;
}

// The rotation's fresh start (DESIGN, open without a kept file): a relay that read past a rotation keeps its
// certificate and the lowest tip of its generation, so after a start, with only a node that leaves the certificate out
// of its proof and serves the retired key's higher tip, that tip is refused. Without the file it is taken, as a fresh
// wallet takes it.
TEST_F(CheckedLedgerTest, AKeptRotationCertificateAndItsFirstTipRefuseTheRetiredKeyAfterAStart) {
  Keep();
  Open(2);
  Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  const TestChain::BeaconKey retired = chain_->beaconKeys().front();
  auto rotated = chain_->rotateBeacon();
  ASSERT_TRUE(rotated) << rotated.error().message;
  const uint64_t certified = rotated.value().block.index;
  Pay(1, "after");
  ASSERT_TRUE(FollowUntilDone());
  const std::string kept = KeptBytes();
  ASSERT_FALSE(kept.empty());

  const uint64_t forged_at = Pay(2, "above");
  auto forged = chain_->signTip(retired, forged_at);
  ASSERT_TRUE(forged) << forged.error().message;
  const auto lie = [tip = forged.value()](LClient::BeaconState& s) {
    s.signedTip = tip;
    s.signedFinal.reset();
    s.certificate.reset();
    s.generationTip.reset();
  };
  Open(1); // started again: node-a only, its proof capped below the rotation
  a_->alter_state = lie;
  a_->proof_cap = certified - 1;
  auto kept_start = FollowUntilDone();
  ASSERT_FALSE(kept_start) << "tip " << kept_start->tip_height;
  EXPECT_EQ(FaultOf(kept_start.error()), CheckFault::kUnreachable) << kept_start.error().message;
  EXPECT_EQ(KeptBytes(), kept);

  std::filesystem::remove(kept_);
  Open(1);
  a_->alter_state = lie;
  a_->proof_cap = certified - 1;
  auto without = FollowUntilDone();
  ASSERT_TRUE(without) << "without the file, as a fresh wallet: " << without.error().message;
  EXPECT_EQ(without->tip_height, forged_at);
}

// At one generation, a takeover's certificate (with a cutover) replaces a rotation's held out of band (pp-ledger B039):
// the beacon's tips above the cutover are refused, and stay refused while a node still shows the rotation's.
TEST_F(CheckedLedgerTest, AtOneGenerationATakeoverCertificateReplacesARotationOne) {
  Keep();
  Open(2);
  const uint64_t cutover = Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  auto rotation = chain_->certifyNextBeacon();
  ASSERT_TRUE(rotation) << rotation.error().message;
  auto takeover = chain_->certifyNextBeacon(cutover);
  ASSERT_TRUE(takeover) << takeover.error().message;
  ASSERT_EQ(rotation.value().key.generation, takeover.value().key.generation);
  b_->alter_state = [certificate = rotation.value().certificate](LClient::BeaconState& s) {
    s.certificate = certificate;
  };
  Pay(1, "above the cutover");
  auto rotation_only = FollowUntilDone();
  ASSERT_TRUE(rotation_only) << "a rotation's certificate alone bounds nothing: " << rotation_only.error().message;
  const std::string kept_rotation = KeptBytes();
  ASSERT_FALSE(kept_rotation.empty());

  a_->alter_state = [certificate = takeover.value().certificate](LClient::BeaconState& s) {
    s.certificate = certificate;
  };
  Pay(2, "further above");
  auto replaced = FollowUntilDone();
  ASSERT_FALSE(replaced) << "tip " << replaced->tip_height;
  EXPECT_EQ(FaultOf(replaced.error()), CheckFault::kUnreachable) << replaced.error().message;
  EXPECT_NE(KeptBytes(), kept_rotation) << "the replacement is kept";

  a_->alter_state = nullptr; // node-a shows none now; node-b still the rotation's
  Pay(3, "higher still");
  auto later = FollowUntilDone();
  ASSERT_FALSE(later) << "the takeover's is held over the rotation's node-b shows: tip " << later->tip_height;
  EXPECT_EQ(FaultOf(later.error()), CheckFault::kUnreachable) << later.error().message;
}

// The kept file never goes down while the certificate kept in it isn't taken yet: a read whose every node refuses it
// (here its signatures don't check; to the reader that is one signed by an admin set no node's proof reaches yet, or
// one offered while a recovery is pending) holds the lower certificate in force, but doesn't write it over the file, so
// a start before another node takes the kept one still has it. Once a certificate of its generation is held, it is old
// and the file moves on.
TEST_F(CheckedLedgerTest, AKeptCertificateNoNodeTakesYetIsNotWrittenOver) {
  Keep();
  Pay(500, "ref-1");
  ASSERT_TRUE(chain_->rotateBeacon());
  Pay(1, "generation 2");
  auto next = chain_->certifyNextBeacon();
  ASSERT_TRUE(next) << next.error().message;
  ASSERT_EQ(next.value().key.generation, 3u);
  LLedger::Record untaken = next.value().certificate;
  ASSERT_FALSE(untaken.signatures.empty());
  untaken.signatures.front().back() ^= 1;
  ASSERT_TRUE(::pp::AtomicFileWrite::Write(kept_, ::pp::ledger::utl::binaryPack(KeptFile{.certificate = untaken})));
  const std::string kept = KeptBytes();

  Open(2);
  auto read = FollowUntilDone();
  ASSERT_TRUE(read) << read.error().message;
  EXPECT_TRUE(KeptBytes() == kept) << "the generation 2 certificate held is not written over the untaken generation 3";

  ASSERT_TRUE(chain_->rotateBeacon());
  Pay(2, "generation 3");
  auto rotated = FollowUntilDone();
  ASSERT_TRUE(rotated) << rotated.error().message;
  EXPECT_TRUE(KeptBytes() != kept) << "generation 3 committed: the kept one is old, and the file moves on";
}

// A certificate an operator hands over (`pp-node operator ledger-certificate`, CheckedLedger::KeptWith) is kept as a
// read that held it would keep it: a relay that never met the takeover, started with only a node that leaves it out,
// refuses the superseded key above the cutover once the next read takes it.
TEST_F(CheckedLedgerTest, ACertificateAnOperatorHandsOverBoundsTheReadsLikeAKeptOne) {
  Keep();
  const uint64_t cutover = Pay(500, "ref-1");
  auto takeover = chain_->certifyNextBeacon(cutover);
  ASSERT_TRUE(takeover) << takeover.error().message;
  const std::string packed = ::pp::ledger::utl::binaryPack(takeover.value().certificate);
  auto claim = CheckedLedger::ClaimOf(packed);
  ASSERT_TRUE(claim) << claim.error().message;
  EXPECT_EQ(claim->network_id, chain_->networkId());
  EXPECT_EQ(claim->generation, 2u);
  EXPECT_EQ(claim->cutover_height, std::optional<uint64_t>(cutover));
  auto kept = CheckedLedger::KeptWith("", packed);
  ASSERT_TRUE(kept) << kept.error().message;
  ASSERT_TRUE(::pp::AtomicFileWrite::Write(kept_, *kept));
  Pay(1, "above the cutover");

  Open(1);
  auto read = FollowUntilDone();
  ASSERT_FALSE(read) << "tip " << read->tip_height;
  EXPECT_EQ(FaultOf(read.error()), CheckFault::kUnreachable) << read.error().message;
  EXPECT_TRUE(KeptBytes() == *kept) << "taken as it was handed over";
}

// What an operator hands over never takes the kept file down: the same certificate leaves it, its tip with it; a
// takeover's replaces a rotation's at one generation, dropping the rotation's tip; a later generation replaces an
// earlier; and anything else is refused. A kept file that doesn't read is replaced, as a read would drop it.
TEST_F(CheckedLedgerTest, AHandedCertificateNeverTakesTheKeptFileDown) {
  const uint64_t cutover = Pay(500, "ref-1");
  auto rotation = chain_->certifyNextBeacon();
  auto takeover = chain_->certifyNextBeacon(cutover);
  auto other_takeover = chain_->certifyNextBeacon(cutover);
  ASSERT_TRUE(rotation && takeover && other_takeover);
  const auto pack = [](const LLedger::Record& r) { return ::pp::ledger::utl::binaryPack(r); };
  EXPECT_FALSE(CheckedLedger::ClaimOf("not a record"));
  EXPECT_FALSE(CheckedLedger::KeptWith("", "not a record"));

  auto tip = chain_->signTip(rotation.value().key, cutover);
  ASSERT_TRUE(tip) << tip.error().message;
  const std::string with_tip = ::pp::ledger::utl::binaryPack(
      KeptFile{.certificate = rotation.value().certificate, .generation_tip = tip.value().ltsToString()});
  auto same = CheckedLedger::KeptWith(with_tip, pack(rotation.value().certificate));
  ASSERT_TRUE(same) << same.error().message;
  EXPECT_TRUE(*same == with_tip) << "the same certificate: the file as it is, its tip with it";

  auto replaced = CheckedLedger::KeptWith(with_tip, pack(takeover.value().certificate));
  ASSERT_TRUE(replaced) << replaced.error().message;
  auto replaced_file = ::pp::ledger::utl::binaryUnpack<KeptFile>(*replaced);
  ASSERT_TRUE(replaced_file);
  EXPECT_TRUE(replaced_file.value().generation_tip.empty()) << "the rotation's tip goes with the rotation's";
  EXPECT_FALSE(CheckedLedger::KeptWith(*replaced, pack(rotation.value().certificate)))
      << "a rotation's over a takeover's at one generation";
  EXPECT_FALSE(CheckedLedger::KeptWith(*replaced, pack(other_takeover.value().certificate)))
      << "a second takeover's at one generation: the first stays";

  ASSERT_TRUE(chain_->rotateBeacon());
  auto third = chain_->certifyNextBeacon();
  ASSERT_TRUE(third) << third.error().message;
  ASSERT_EQ(third.value().key.generation, 3u);
  auto later = CheckedLedger::KeptWith(*replaced, pack(third.value().certificate));
  ASSERT_TRUE(later) << later.error().message;
  EXPECT_FALSE(CheckedLedger::KeptWith(*later, pack(takeover.value().certificate))) << "an earlier generation";

  auto over_garbage = CheckedLedger::KeptWith("not a kept file", pack(rotation.value().certificate));
  ASSERT_TRUE(over_garbage) << over_garbage.error().message;
  EXPECT_TRUE(*over_garbage == *CheckedLedger::KeptWith("", pack(rotation.value().certificate)));
}

// A kept takeover's certificate of generation 2 no node takes, and the chain committing a rotation's of generation 2:
// the committed one carries its cutover (the block before its commit), so it supersedes the kept one, and the file
// holds the chain's.
TEST_F(CheckedLedgerTest, AKeptCertificateTheChainsCommitSupersedesLeavesTheFile) {
  Keep();
  const uint64_t cutover = Pay(500, "ref-1");
  auto takeover = chain_->certifyNextBeacon(cutover);
  ASSERT_TRUE(takeover) << takeover.error().message;
  LLedger::Record untaken = takeover.value().certificate;
  ASSERT_FALSE(untaken.signatures.empty());
  untaken.signatures.front().back() ^= 1;
  ASSERT_TRUE(::pp::AtomicFileWrite::Write(kept_, ::pp::ledger::utl::binaryPack(KeptFile{.certificate = untaken})));
  const std::string kept = KeptBytes();
  ASSERT_TRUE(chain_->rotateBeacon());
  Pay(1, "generation 2");

  Open(2);
  ASSERT_TRUE(FollowUntilDone());
  Pay(2, "next");
  auto next = FollowUntilDone();
  ASSERT_TRUE(next) << next.error().message;
  EXPECT_TRUE(KeptBytes() != kept) << "the kept one is superseded: the file holds the chain's";
}

// The admin set changed along the chain, then a takeover's certificate of generation 3 the new set signed, kept: a node
// whose proof stops before the change can't take it (its authority holds the old set), and another node's can. Started
// with the first node only, the kept certificate stays pending: the read goes on bounded as a fresh start, and the
// generation 2 certificate it holds is not written over the kept one. Started with both, the second node takes it, so
// both tips above the cutover are refused; and from there the file is written again, a tip of generation 3 with it.
TEST_F(CheckedLedgerTest, AKeptCertificateOneNodesAuthorityCantTakeIsTakenUnderAnothers) {
  Keep();
  Open(2);
  Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  ASSERT_TRUE(chain_->rotateBeacon());
  Pay(1, "generation 2");
  ASSERT_TRUE(FollowUntilDone());
  auto changed = chain_->changeAdminSet();
  ASSERT_TRUE(changed) << changed.error().message;
  const uint64_t admin_change = changed.value().block.index;
  Pay(2, "new admin set");
  const uint64_t cutover = Pay(3, "cutover");
  ASSERT_TRUE(FollowUntilDone());
  auto takeover = chain_->certifyNextBeacon(cutover);
  ASSERT_TRUE(takeover) << takeover.error().message;
  ASSERT_EQ(takeover.value().key.generation, 3u);
  auto kept = CheckedLedger::KeptWith(KeptBytes(), ::pp::ledger::utl::binaryPack(takeover.value().certificate));
  ASSERT_TRUE(kept) << kept.error().message;
  ASSERT_TRUE(::pp::AtomicFileWrite::Write(kept_, *kept));
  const uint64_t above = Pay(4, "above the cutover");

  Open(1); // node-a only, its proof before the admin set changed
  a_->proof_cap = admin_change - 1;
  auto alone = FollowUntilDone();
  ASSERT_TRUE(alone) << "a kept certificate no node takes bounds nothing: " << alone.error().message;
  EXPECT_TRUE(KeptBytes() == *kept) << "the generation 2 certificate held is not written over the pending one";

  Open(2); // node-a as before, node-b with the whole proof
  a_->proof_cap = admin_change - 1;
  auto both = FollowUntilDone();
  ASSERT_FALSE(both) << "tip " << both->tip_height;
  EXPECT_EQ(FaultOf(both.error()), CheckFault::kUnreachable) << both.error().message;

  auto first_of_3 = chain_->signTip(takeover.value().key, above);
  ASSERT_TRUE(first_of_3) << first_of_3.error().message;
  b_->alter_state = [tip = first_of_3.value()](LClient::BeaconState& s) { s.generationTip = tip; };
  ASSERT_FALSE(FollowUntilDone());
  EXPECT_TRUE(KeptBytes() != *kept) << "taken: the file is written again, the generation 3 tip with it";
}

// The beacon's key signs two blocks at one height (an equivocation): node-a serves the second block and its tip,
// node-b the chain's. Both verify, so the relay holds the chain in doubt and stops (kInDoubt), and says so after.
TEST_F(CheckedLedgerTest, TwoTipsTheKeySignedAtOneHeightPutTheChainInDoubt) {
  Open(2);
  Pay(500, "ref-1");
  ASSERT_TRUE(FollowUntilDone());
  const uint64_t height = Pay(1, "signed twice");
  LClient client;
  client.setTransport(chain_->transport());
  auto block = client.fetchBlock(height);
  ASSERT_TRUE(block) << block.error().message;
  LLedger::ChainNode other = block.value();
  other.block.timestamp += 1;
  other.hash = ::pp::ledger::utl::sha256Raw(other.block.headerToString());
  ASSERT_NE(other.hash, block.value().hash);
  auto second = chain_->signTip(chain_->beaconKeys().back(), height, other.hash);
  ASSERT_TRUE(second) << second.error().message;
  a_->alter_state = [tip = second.value()](LClient::BeaconState& s) {
    s.signedTip = tip;
    s.signedFinal.reset();
  };
  a_->alter_block = [other](LLedger::ChainNode& b) {
    if (b.block.index == other.block.index) {
      b = other;
    }
  };

  auto read = FollowUntilDone();
  ASSERT_FALSE(read) << "tip " << read->tip_height;
  EXPECT_EQ(FaultOf(read.error()), CheckFault::kInDoubt) << read.error().message;
  EXPECT_NE(read.error().message.find("signed two blocks at height " + std::to_string(height)), std::string::npos)
      << read.error().message;
  a_->alter_state = nullptr;
  a_->alter_block = nullptr;
  auto after = ledger_->Follow();
  ASSERT_FALSE(after);
  EXPECT_EQ(FaultOf(after.error()), CheckFault::kInDoubt) << "held in doubt: " << after.error().message;
}

} // namespace
