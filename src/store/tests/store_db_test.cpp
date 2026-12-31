#include "node/store/StoreDb.h"

#include <gtest/gtest.h>
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

#include "../../testing/KilledWhileWriting.h"
#include "../../testing/SqliteIntegrity.h"
#include "node/Names.h"

namespace pp::core {}
namespace core = ::pp::core;
using namespace ::pp::core;

using namespace pp::node;
using store::AccountStanding;
using store::HoldAsk;
using store::HoldRefusal;
using store::Reader;
using store::RelayStanding;
using store::StoreDb;
using store::StoreLimits;

namespace {

constexpr int64_t kSecond = 1000;
constexpr int64_t kDay = 24LL * 3600 * 1000;
constexpr uint64_t kMiB = 1024 * 1024;

/** A distinct id per `seed`: the id of `seed` bytes of 0x5a (any bytes do here; the store never hashes). */
BlobId IdOf(uint8_t seed) {
  std::vector<uint8_t> bytes(seed, 0x5a);
  return BlobId::Of(bytes);
}

class StoreDbTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("pp-store-db-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  }
  void TearDown() override {
    db_.reset();
    std::filesystem::remove_all(dir_);
  }

  StoreDb& Open(StoreLimits limits = {}) {
    db_.reset();
    StoreDb::Options options;
    options.limits = limits;
    options.clock = [this] { return now_; };
    options.disk_free = [this]() -> std::optional<uint64_t> { return disk_free_; };
    auto opened = StoreDb::Open(dir_.string(), std::move(options));
    EXPECT_TRUE(static_cast<bool>(opened)) << (opened ? "" : opened.error().message);
    db_ = std::move(*opened);
    return *db_;
  }

  HoldAsk Ask(const std::string& account, const BlobId& id, uint64_t length, int64_t until = 0) const {
    HoldAsk ask;
    ask.account_id = account;
    ask.blob_id = id;
    ask.byte_length = length;
    ask.until = until;
    return ask;
  }

  HoldRefusal Refusal(const HoldAsk& ask) {
    auto held = db_->Hold(ask);
    EXPECT_TRUE(static_cast<bool>(held)) << (held ? "" : held.error().message);
    return held ? held->refusal : HoldRefusal::kInvalidRequest;
  }

  void LandAll(const BlobId& id) {
    auto blob = db_->Blob(id);
    ASSERT_TRUE(blob && *blob);
    for (uint64_t i = 0; i < (*blob)->chunk_count; ++i) {
      ASSERT_TRUE(db_->ChunkLanded(id, i));
    }
  }

  std::filesystem::path dir_;
  int64_t now_ = 1'764'201'600'000; // a day's start, UTC
  std::optional<uint64_t> disk_free_ = uint64_t{1} << 40;
  std::unique_ptr<StoreDb> db_;
};

TEST_F(StoreDbTest, AHoldOfANewBlobIsPendingWithEveryChunkNeeded) {
  auto& db = Open();
  const BlobId id = IdOf(1);
  auto held = db.Hold(Ask("alice", id, 3 * kMiB + 5, now_ + kDay));
  ASSERT_TRUE(held);
  EXPECT_EQ(held->refusal, HoldRefusal::kNone);
  EXPECT_EQ(held->answer.state, StoreState::kPending);
  EXPECT_EQ(held->answer.chunk_count, 4u);
  EXPECT_EQ(held->answer.until, now_ + kDay);
  ASSERT_EQ(held->answer.need.size(), 1u);
  EXPECT_EQ(held->answer.need[0], (StoreChunkRange{0, 4}));

  auto landed = db.ChunkLanded(id, 2);
  ASSERT_TRUE(landed);
  EXPECT_EQ(landed->need_count, 3u);
  EXPECT_FALSE(landed->completed);
  auto again = db.ChunkLanded(id, 2);
  ASSERT_TRUE(again);
  EXPECT_TRUE(again->already);

  auto blob = db.Blob(id);
  ASSERT_TRUE(blob && *blob);
  const auto need = StoreDb::NeedOf(**blob, 64);
  ASSERT_EQ(need.size(), 2u);
  EXPECT_EQ(need[0], (StoreChunkRange{0, 2}));
  EXPECT_EQ(need[1], (StoreChunkRange{3, 4}));

  for (uint64_t i : {0u, 1u}) {
    ASSERT_TRUE(db.ChunkLanded(id, i));
  }
  auto last = db.ChunkLanded(id, 3);
  ASSERT_TRUE(last);
  EXPECT_TRUE(last->completed);
  EXPECT_EQ(last->need_count, 0u);
}

TEST_F(StoreDbTest, AHoldOfABlobTheNodeHasNeedsNoUpload) {
  auto& db = Open();
  const BlobId id = IdOf(1);
  ASSERT_EQ(Refusal(Ask("alice", id, 10)), HoldRefusal::kNone);
  LandAll(id);
  auto held = db.Hold(Ask("bob", id, 10, now_ + kDay));
  ASSERT_TRUE(held);
  EXPECT_EQ(held->refusal, HoldRefusal::kNone);
  EXPECT_EQ(held->answer.state, StoreState::kComplete);
  EXPECT_TRUE(held->answer.need.empty());
}

TEST_F(StoreDbTest, TheRequestIsCheckedFirst) {
  auto& db = Open();
  const BlobId id = IdOf(1);
  EXPECT_EQ(Refusal(Ask("alice", id, 0)), HoldRefusal::kInvalidRequest);
  EXPECT_EQ(Refusal(Ask("alice", id, 10, now_)), HoldRefusal::kInvalidRequest); // not ahead
  EXPECT_EQ(Refusal(Ask("alice", BlobId(), 10)), HoldRefusal::kInvalidRequest);
  ASSERT_EQ(Refusal(Ask("alice", id, 10)), HoldRefusal::kNone);
  EXPECT_EQ(Refusal(Ask("bob", id, 11)), HoldRefusal::kInvalidRequest); // not the blob's length
  (void)db;
}

TEST_F(StoreDbTest, WhatIsNotOfferedIsRefusedNotShortened) {
  StoreLimits limits;
  limits.max_hold_s = 7 * 24 * 3600;
  auto& db = Open(limits);
  const BlobId id = IdOf(1);
  EXPECT_EQ(Refusal(Ask("alice", id, 10)), HoldRefusal::kNotOffered); // no end under a limit
  EXPECT_EQ(Refusal(Ask("alice", id, 10, now_ + 8 * kDay)), HoldRefusal::kNotOffered);
  EXPECT_EQ(Refusal(Ask("alice", id, 10, now_ + 7 * kDay)), HoldRefusal::kNone);
  HoldAsk anyone = Ask("bob", id, 10, now_ + kDay);
  anyone.read = StoreRead::kAnyone;
  EXPECT_EQ(Refusal(anyone), HoldRefusal::kNotOffered);
  anyone.anyone_allowed = true;
  EXPECT_EQ(Refusal(anyone), HoldRefusal::kNone);
  auto blob = db.Blob(id);
  ASSERT_TRUE(blob && *blob);
  EXPECT_TRUE((*blob)->is_public);
}

TEST_F(StoreDbTest, EachHolderIsChargedTheFullLengthAndTheBudgetCountsTheBlobOnce) {
  StoreLimits limits;
  limits.quota_bytes = 3 * kMiB;
  limits.max_total_bytes = 4 * kMiB;
  auto& db = Open(limits);
  const BlobId a = IdOf(1);
  const BlobId b = IdOf(2);
  ASSERT_EQ(Refusal(Ask("alice", a, 2 * kMiB)), HoldRefusal::kNone);
  ASSERT_EQ(Refusal(Ask("bob", a, 2 * kMiB)), HoldRefusal::kNone);            // the budget holds 2 MiB still
  EXPECT_EQ(Refusal(Ask("alice", b, 2 * kMiB)), HoldRefusal::kQuotaExceeded); // 4 MiB > 3 MiB
  ASSERT_EQ(Refusal(Ask("carol", b, 2 * kMiB)), HoldRefusal::kNone);          // 4 MiB of 4 in the budget
  EXPECT_EQ(Refusal(Ask("dave", IdOf(3), 1)), HoldRefusal::kFull);
  auto alice = db.UseOf("alice");
  ASSERT_TRUE(alice);
  EXPECT_EQ(alice->bytes_held, 2 * kMiB);
  auto totals = db.Totals();
  ASSERT_TRUE(totals);
  EXPECT_EQ(totals->bytes, 4 * kMiB);
  EXPECT_EQ(totals->blobs, 2u);
  EXPECT_EQ(totals->holds, 3u);
  EXPECT_EQ(totals->largest_account_bytes, 2 * kMiB);
}

TEST_F(StoreDbTest, OneBlobsSizeAndTheOwnersQuota) {
  StoreLimits limits;
  limits.quota_bytes = 4 * kMiB;
  limits.max_blob_bytes = 2 * kMiB;
  limits.max_total_bytes = 64 * kMiB;
  Open(limits);
  EXPECT_EQ(Refusal(Ask("alice", IdOf(1), 3 * kMiB)), HoldRefusal::kBlobTooLarge);
  HoldAsk owner = Ask("owner", IdOf(2), 2 * kMiB);
  owner.owner = true;
  EXPECT_EQ(Refusal(owner), HoldRefusal::kNone);
  limits.max_blob_bytes = 0; // the asker's quota; the owner's is the budget
  Open(limits);
  owner = Ask("owner", IdOf(3), 10 * kMiB);
  owner.owner = true;
  EXPECT_EQ(Refusal(owner), HoldRefusal::kNone);
  EXPECT_EQ(Refusal(Ask("alice", IdOf(4), 5 * kMiB)), HoldRefusal::kBlobTooLarge);
}

TEST_F(StoreDbTest, PendingHoldsAreLimitedAndTheDiskReserveIsKept) {
  StoreLimits limits;
  limits.max_pending = 2;
  limits.disk_reserve_bytes = 10 * kMiB;
  auto& db = Open(limits);
  ASSERT_EQ(Refusal(Ask("alice", IdOf(1), 10)), HoldRefusal::kNone);
  ASSERT_EQ(Refusal(Ask("alice", IdOf(2), 10)), HoldRefusal::kNone);
  EXPECT_EQ(Refusal(Ask("alice", IdOf(3), 10)), HoldRefusal::kPendingLimit);
  LandAll(IdOf(1));
  EXPECT_EQ(Refusal(Ask("alice", IdOf(3), 10)), HoldRefusal::kNone);

  // The disk: the reserve, the missing bytes of what is pending (20), and the new blob.
  disk_free_ = 10 * kMiB + 20 + 4 * kMiB - 1;
  EXPECT_EQ(Refusal(Ask("bob", IdOf(4), 4 * kMiB)), HoldRefusal::kFull);
  disk_free_ = 10 * kMiB + 20 + 4 * kMiB;
  EXPECT_EQ(Refusal(Ask("bob", IdOf(4), 4 * kMiB)), HoldRefusal::kNone);
  (void)db;
}

TEST_F(StoreDbTest, ChangingAHoldAndReleasingIt) {
  auto& db = Open();
  const BlobId id = IdOf(1);
  ASSERT_EQ(Refusal(Ask("alice", id, 10, now_ + kDay)), HoldRefusal::kNone);
  ASSERT_EQ(Refusal(Ask("alice", id, 10, now_ + 3 * kDay)), HoldRefusal::kNone);
  auto page = db.List("alice", std::nullopt, 10);
  ASSERT_TRUE(page);
  ASSERT_EQ(page->rows.size(), 1u);
  EXPECT_EQ(page->rows[0].until, now_ + 3 * kDay);
  EXPECT_EQ(page->rows[0].state, StoreState::kPending);
  EXPECT_EQ(page->rows[0].need_count, std::optional<uint64_t>(1));
  auto released = db.Release("alice", id);
  ASSERT_TRUE(released);
  EXPECT_TRUE(*released);
  released = db.Release("alice", id);
  ASSERT_TRUE(released);
  EXPECT_FALSE(*released); // releasing what isn't held succeeds
  auto unheld = db.TakeUnheld();
  ASSERT_TRUE(unheld);
  ASSERT_EQ(unheld->size(), 1u);
  EXPECT_EQ((*unheld)[0], id);
}

TEST_F(StoreDbTest, ListPagesByBlobId) {
  auto& db = Open();
  for (uint8_t seed = 1; seed <= 5; ++seed) {
    ASSERT_EQ(Refusal(Ask("alice", IdOf(seed), 10)), HoldRefusal::kNone);
    LandAll(IdOf(seed));
  }
  std::vector<BlobId> seen;
  std::optional<BlobId> after;
  for (int pages = 0; pages < 5; ++pages) {
    auto page = db.List("alice", after, 2);
    ASSERT_TRUE(page);
    for (const auto& row : page->rows) {
      seen.push_back(row.blob_id);
      EXPECT_EQ(row.state, StoreState::kComplete);
      EXPECT_FALSE(row.need_count);
    }
    if (!page->next) {
      break;
    }
    after = page->next;
  }
  ASSERT_EQ(seen.size(), 5u);
  EXPECT_TRUE(std::is_sorted(seen.begin(), seen.end()));
}

TEST_F(StoreDbTest, AGraceLetsAnAccountShortenButNotAdd) {
  auto& db = Open();
  const BlobId kept = IdOf(1);
  const BlobId pending = IdOf(2);
  ASSERT_EQ(Refusal(Ask("alice", kept, 10, now_ + 10 * kDay)), HoldRefusal::kNone);
  LandAll(kept);
  ASSERT_EQ(Refusal(Ask("alice", pending, 10)), HoldRefusal::kNone);

  ASSERT_TRUE(db.Settle("alice", RelayStanding::kActive));
  auto standing = db.Settle("alice", RelayStanding::kNotActive);
  ASSERT_TRUE(standing);
  EXPECT_EQ(standing->kind, AccountStanding::Kind::kGrace);
  EXPECT_EQ(standing->grace_until, now_ + 30 * kDay);
  ASSERT_TRUE(db.Holds("alice", kept));
  EXPECT_TRUE(*db.Holds("alice", kept));
  EXPECT_FALSE(*db.Holds("alice", pending)); // its pending holds end when grace starts

  HoldAsk shorter = Ask("alice", kept, 10, now_ + 5 * kDay);
  shorter.may_add = false;
  EXPECT_EQ(Refusal(shorter), HoldRefusal::kNone);
  HoldAsk longer = Ask("alice", kept, 10, now_ + 6 * kDay);
  longer.may_add = false;
  EXPECT_EQ(Refusal(longer), HoldRefusal::kReadOnly);
  HoldAsk wider = shorter;
  wider.read = StoreRead::kAnyone;
  wider.anyone_allowed = true;
  EXPECT_EQ(Refusal(wider), HoldRefusal::kReadOnly);
  HoldAsk fresh = Ask("alice", IdOf(3), 10, now_ + kDay);
  fresh.may_add = false;
  EXPECT_EQ(Refusal(fresh), HoldRefusal::kReadOnly);

  // Active again: the grace ends.
  standing = db.Settle("alice", RelayStanding::kActive);
  ASSERT_TRUE(standing);
  EXPECT_EQ(standing->kind, AccountStanding::Kind::kActive);
  now_ += 40 * kDay;
  standing = db.Settle("alice", RelayStanding::kActive);
  ASSERT_TRUE(standing);
  EXPECT_EQ(standing->kind, AccountStanding::Kind::kActive);
}

TEST_F(StoreDbTest, AGraceEndsTheHoldsWhenItEndsAndIsGivenOnce) {
  auto& db = Open();
  ASSERT_EQ(Refusal(Ask("alice", IdOf(1), 10)), HoldRefusal::kNone);
  LandAll(IdOf(1));
  ASSERT_TRUE(db.Settle("alice", RelayStanding::kActive));
  ASSERT_TRUE(db.Settle("alice", RelayStanding::kNotActive));
  now_ += 30 * kDay - 1;
  auto standing = db.Settle("alice", RelayStanding::kNotActive);
  ASSERT_TRUE(standing);
  EXPECT_EQ(standing->kind, AccountStanding::Kind::kGrace);
  now_ += 1;
  standing = db.Settle("alice", RelayStanding::kNotActive);
  ASSERT_TRUE(standing);
  EXPECT_EQ(standing->kind, AccountStanding::Kind::kGone);
  EXPECT_FALSE(*db.Holds("alice", IdOf(1)));
  // Stopped again later: no second grace.
  now_ += kDay;
  standing = db.Settle("alice", RelayStanding::kNotActive);
  ASSERT_TRUE(standing);
  EXPECT_EQ(standing->kind, AccountStanding::Kind::kGone);
}

TEST_F(StoreDbTest, NoGraceForAnAccountThatKeepsNothingOrIsGone) {
  auto& db = Open();
  auto standing = db.Settle("stranger", RelayStanding::kNotActive);
  ASSERT_TRUE(standing);
  EXPECT_EQ(standing->kind, AccountStanding::Kind::kGone);

  ASSERT_EQ(Refusal(Ask("admitted", IdOf(1), 10)), HoldRefusal::kNone);
  ASSERT_TRUE(db.Settle("admitted", RelayStanding::kAdmitted));
  standing = db.Settle("admitted", RelayStanding::kNotActive); // its payment never became final
  ASSERT_TRUE(standing);
  EXPECT_EQ(standing->kind, AccountStanding::Kind::kGone);
  EXPECT_FALSE(*db.Holds("admitted", IdOf(1)));

  ASSERT_EQ(Refusal(Ask("abuser", IdOf(2), 10)), HoldRefusal::kNone);
  ASSERT_TRUE(db.Settle("abuser", RelayStanding::kActive));
  auto purged = db.Purge("abuser");
  ASSERT_TRUE(purged);
  EXPECT_EQ(*purged, 1);
  standing = db.Settle("abuser", RelayStanding::kNotActive);
  ASSERT_TRUE(standing);
  EXPECT_EQ(standing->kind, AccountStanding::Kind::kGone);
}

TEST_F(StoreDbTest, AKeyIsKeptForTheGrace) {
  auto& db = Open();
  auto key = db.KeyOf("alice");
  ASSERT_TRUE(key);
  EXPECT_FALSE(*key);
  ASSERT_TRUE(db.KeepKey("alice", "k1"));
  ASSERT_TRUE(db.KeepKey("alice", "k2"));
  key = db.KeyOf("alice");
  ASSERT_TRUE(key);
  EXPECT_EQ(*key, std::optional<std::string>("k2"));
}

TEST_F(StoreDbTest, HoldsEndAtTheirTimeAndPendingOnesWithoutProgress) {
  StoreLimits limits;
  limits.pending_s = 3600;
  auto& db = Open(limits);
  ASSERT_EQ(Refusal(Ask("alice", IdOf(1), 10, now_ + kDay)), HoldRefusal::kNone);
  LandAll(IdOf(1));
  ASSERT_EQ(Refusal(Ask("alice", IdOf(2), 2 * kMiB)), HoldRefusal::kNone);
  ASSERT_EQ(Refusal(Ask("bob", IdOf(2), 2 * kMiB)), HoldRefusal::kNone);

  now_ += 3000 * kSecond;
  ASSERT_TRUE(db.ChunkLanded(IdOf(2), 0)); // progress: its time starts again
  now_ += 3000 * kSecond;
  auto ended = db.EndDue();
  ASSERT_TRUE(ended);
  EXPECT_EQ(ended->holds, 0);
  now_ += 600 * kSecond;
  ended = db.EndDue();
  ASSERT_TRUE(ended);
  EXPECT_EQ(ended->holds, 2); // both holders of the stalled blob

  now_ = 1'764'201'600'000 + kDay;
  ended = db.EndDue();
  ASSERT_TRUE(ended);
  EXPECT_EQ(ended->holds, 1);
  auto unheld = db.TakeUnheld();
  ASSERT_TRUE(unheld);
  EXPECT_EQ(unheld->size(), 2u);
}

TEST_F(StoreDbTest, ReadAllowancesPerDay) {
  StoreLimits limits;
  limits.read_bytes_per_day = 3 * kMiB;
  limits.public_peer_read_bytes_per_day = 2 * kMiB;
  limits.public_read_bytes_per_day = 3 * kMiB;
  auto& db = Open(limits);
  const Reader alice{Reader::Kind::kAccount, "alice"};
  for (int i = 0; i < 3; ++i) {
    auto took = db.TakeRead(alice, kMiB);
    ASSERT_TRUE(took);
    EXPECT_FALSE(*took);
  }
  auto refused = db.TakeRead(alice, 1);
  ASSERT_TRUE(refused);
  ASSERT_TRUE(*refused);
  EXPECT_EQ(**refused, now_ + kDay);
  auto use = db.UseOf("alice");
  ASSERT_TRUE(use);
  EXPECT_EQ(use->read_bytes_today, 3 * kMiB);

  const Reader owner{Reader::Kind::kOwner, "owner"};
  auto took = db.TakeRead(owner, 100 * kMiB);
  ASSERT_TRUE(took);
  EXPECT_FALSE(*took);

  const Reader p1{Reader::Kind::kStranger, "QmOne"};
  const Reader p2{Reader::Kind::kStranger, "QmTwo"};
  EXPECT_FALSE(*db.TakeRead(p1, 2 * kMiB));
  EXPECT_TRUE(*db.TakeRead(p1, 1));     // its own cap
  EXPECT_FALSE(*db.TakeRead(p2, kMiB)); // 3 MiB of all strangers'
  EXPECT_TRUE(*db.TakeRead(p2, 1));     // all strangers' cap

  now_ += kDay;
  EXPECT_FALSE(*db.TakeRead(alice, kMiB)); // a new day
  ASSERT_TRUE(db.DropOldReads());
}

TEST_F(StoreDbTest, AWithheldBlobIsRefusedAndListedAsWithheld) {
  auto& db = Open();
  const BlobId id = IdOf(1);
  ASSERT_EQ(Refusal(Ask("alice", id, 10)), HoldRefusal::kNone);
  LandAll(id);
  ASSERT_TRUE(db.Withhold(id));
  EXPECT_EQ(Refusal(Ask("bob", id, 10)), HoldRefusal::kBlobWithheld);
  auto page = db.List("alice", std::nullopt, 10);
  ASSERT_TRUE(page);
  ASSERT_EQ(page->rows.size(), 1u);
  EXPECT_EQ(page->rows[0].state, StoreState::kWithheld);
  // Its mark outlives the blob.
  ASSERT_TRUE(db.Release("alice", id));
  ASSERT_TRUE(db.TakeUnheld());
  EXPECT_EQ(Refusal(Ask("bob", id, 10)), HoldRefusal::kBlobWithheld);
  ASSERT_TRUE(db.Unwithhold(id));
  EXPECT_EQ(Refusal(Ask("bob", id, 10)), HoldRefusal::kNone);
}

// STORE.md § Read by anyone: reports of public blobs only, bounded per peer per day and in all.
TEST_F(StoreDbTest, ReportsAreBoundedPerPeerAndInAll) {
  StoreLimits limits;
  limits.max_pending = 100;
  auto& db = Open(limits);
  std::vector<BlobId> open;
  for (uint8_t seed = 1; seed <= StoreDb::kMaxReportsPerPeerPerDay + 1; ++seed) {
    HoldAsk ask = Ask("owner", IdOf(seed), seed);
    ask.read = StoreRead::kAnyone;
    ask.anyone_allowed = true;
    ASSERT_EQ(Refusal(ask), HoldRefusal::kNone);
    open.push_back(ask.blob_id);
  }
  for (const BlobId& id : open) {
    ASSERT_TRUE(db.Report(id, "QmPeer", "spam"));
  }
  EXPECT_EQ(db.Reports(100)->size(), static_cast<size_t>(StoreDb::kMaxReportsPerPeerPerDay)) << "a day's worth";
  EXPECT_TRUE(*db.Report(open[0], "QmPeer", std::string(400, 'x') + "\xc3\xa9")) << "its own again replaces it";
  auto reports = db.Reports(100).value();
  EXPECT_EQ(reports.size(), static_cast<size_t>(StoreDb::kMaxReportsPerPeerPerDay));
  const auto replaced =
      std::find_if(reports.begin(), reports.end(), [&](const auto& r) { return r.blob_id == open[0]; });
  ASSERT_NE(replaced, reports.end());
  EXPECT_EQ(replaced->reason, std::string(StoreDb::kMaxReportReasonBytes, 'x')) << "cut, not mid-character";
  EXPECT_FALSE(*db.Report(open.back(), "QmPeer", "late")) << "past today's bound";
  EXPECT_TRUE(*db.Report(open.back(), "QmOtherPeer", "spam"));
  now_ += kDay;
  EXPECT_TRUE(*db.Report(open.back(), "QmPeer", "a new day"));

  // A hold for accounts only, a blob it doesn't have: no report.
  ASSERT_EQ(Refusal(Ask("alice", IdOf(100), 100)), HoldRefusal::kNone);
  EXPECT_FALSE(*db.Report(IdOf(100), "QmPeer2", "spam"));
  EXPECT_FALSE(*db.Report(IdOf(101), "QmPeer2", "spam"));

  // In all: once full, only a report already kept is replaced.
  int64_t kept = static_cast<int64_t>(db.Reports(StoreDb::kMaxReports + 1)->size());
  for (int i = 0; kept < StoreDb::kMaxReports; ++i, ++kept) {
    ASSERT_TRUE(*db.Report(open[0], "QmMany" + std::to_string(i), "spam"));
  }
  EXPECT_FALSE(*db.Report(open[1], "QmOneMore", "spam"));
  EXPECT_TRUE(*db.Report(open[0], "QmMany0", "still"));
  ASSERT_TRUE(db.DropReports(open[0]));
  EXPECT_TRUE(*db.Report(open[1], "QmOneMore", "spam"));
}

TEST_F(StoreDbTest, ALostChunkDamagesACompleteBlob) {
  auto& db = Open();
  const BlobId id = IdOf(1);
  ASSERT_EQ(Refusal(Ask("alice", id, 2 * kMiB)), HoldRefusal::kNone);
  LandAll(id);
  ASSERT_TRUE(db.ChunkLost(id, 1));
  auto blob = db.Blob(id);
  ASSERT_TRUE(blob && *blob);
  EXPECT_EQ((*blob)->state, StoreState::kDamaged);
  EXPECT_EQ((*blob)->NeedCount(), 1u);
  auto landed = db.ChunkLanded(id, 1);
  ASSERT_TRUE(landed);
  EXPECT_TRUE(landed->completed);
  blob = db.Blob(id);
  EXPECT_EQ((*blob)->state, StoreState::kComplete);
}

// projects/store DESIGN § 11: what the owner's page and the metrics read.
TEST_F(StoreDbTest, TheTotalsSayWhatTheOperatorSees) {
  StoreLimits limits;
  limits.max_pending = 10;
  auto& db = Open(limits);
  const BlobId kept = IdOf(1);
  const BlobId shared = IdOf(2);
  ASSERT_EQ(Refusal(Ask("alice", kept, 2 * kMiB, now_ + kDay)), HoldRefusal::kNone);
  LandAll(kept);
  ASSERT_TRUE(db.ChunkLost(kept, 0));
  HoldAsk open = Ask("owner", shared, 3 * kMiB);
  open.read = StoreRead::kAnyone;
  open.anyone_allowed = true;
  ASSERT_EQ(Refusal(open), HoldRefusal::kNone);
  ASSERT_EQ(Refusal(Ask("alice", shared, 3 * kMiB)), HoldRefusal::kNone);
  ASSERT_TRUE(*db.Report(shared, "QmPeer", "spam"));
  ASSERT_FALSE(*db.TakeRead(Reader{Reader::Kind::kAccount, "alice"}, 5));
  ASSERT_FALSE(*db.TakeRead(Reader{Reader::Kind::kStranger, "QmPeer"}, 7));

  auto totals = db.Totals();
  ASSERT_TRUE(totals) << totals.error().message;
  EXPECT_EQ(totals->blobs, 2u);
  EXPECT_EQ(totals->bytes, 5 * kMiB) << "each blob once";
  EXPECT_EQ(totals->damaged, 1u);
  EXPECT_EQ(totals->damaged_chunks, 1u);
  EXPECT_EQ(totals->pending, 1u);
  EXPECT_EQ(totals->holds, 3u);
  EXPECT_EQ(totals->holds_expiring, 1u);
  EXPECT_EQ(totals->holds_public, 1u);
  EXPECT_EQ(totals->reports, 1u);
  EXPECT_EQ(totals->largest_account_bytes, 5 * kMiB) << "alice holds both";
  EXPECT_EQ(totals->read_bytes_accounts, 5u);
  EXPECT_EQ(totals->read_bytes_strangers, 7u);

  // The operator deletes a blob's bytes: every hold ends, the withheld mark stays.
  ASSERT_TRUE(db.Withhold(shared));
  auto ended = db.EndHoldsOf(shared);
  ASSERT_TRUE(ended);
  EXPECT_EQ(*ended, 2);
  auto gone = db.TakeUnheld();
  ASSERT_TRUE(gone);
  ASSERT_EQ(gone->size(), 1u);
  EXPECT_EQ((*gone)[0], shared);
  EXPECT_TRUE(*db.IsWithheld(shared));
  EXPECT_EQ(db.Totals()->reports, 0u) << "its reports went with it";
}

TEST_F(StoreDbTest, KeptAcrossARestartAndANewerSchemaRefused) {
  Open();
  ASSERT_EQ(Refusal(Ask("alice", IdOf(1), 10)), HoldRefusal::kNone);
  auto& db = Open();
  EXPECT_TRUE(*db.Holds("alice", IdOf(1)));
  db_.reset();
  {
    sqlite3* raw = nullptr;
    ASSERT_EQ(sqlite3_open((dir_ / StoreDb::kFileName).string().c_str(), &raw), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(raw, "PRAGMA user_version=99", nullptr, nullptr, nullptr), SQLITE_OK);
    sqlite3_close(raw);
  }
  auto opened = StoreDb::Open(dir_.string(), {});
  ASSERT_FALSE(opened);
  EXPECT_NE(opened.error().message.find("newer"), std::string::npos);
}

} // namespace

TEST_F(StoreDbTest, AProcessEndedMidHoldLeavesEveryHoldWholeForTheNextStart) {
#if defined(_WIN32)
  GTEST_SKIP() << "POSIX: the child process is forked";
#else
  constexpr uint64_t kLength = 1000; // one chunk
  Open();
  db_.reset();
  const bool killed = pp::node::testing::KilledWhileWriting(
      [&] {
        StoreDb::Options options;
        options.clock = [this] { return now_; };
        options.disk_free = [this]() -> std::optional<uint64_t> { return disk_free_; };
        auto opened = StoreDb::Open(dir_.string(), std::move(options));
        if (!opened) {
          return;
        }
        for (uint64_t i = 0;; ++i) {
          const std::string text = "blob " + std::to_string(i);
          const BlobId id = BlobId::Of(std::vector<uint8_t>(text.begin(), text.end()));
          (void)(*opened)->Hold(Ask("account:a", id, kLength));
          (void)(*opened)->ChunkLanded(id, 0);
        }
      },
      std::chrono::milliseconds(400));
  ASSERT_TRUE(killed) << "the writer ended before the kill";
  EXPECT_EQ(pp::node::testing::SqliteIntegrity((dir_ / StoreDb::kFileName).string()), "ok");

  auto& db = Open();
  auto totals = db.Totals();
  ASSERT_TRUE(totals);
  ASSERT_GT(totals->holds, 0u) << "nothing was written before the kill";
  EXPECT_EQ(totals->blobs, totals->holds) << "a hold without its blob, or a blob without its hold";
  EXPECT_LE(totals->pending, 1u) << "at most the hold the kill came between was not landed";
  EXPECT_EQ(totals->bytes, totals->blobs * kLength);
  auto use = db.UseOf("account:a");
  ASSERT_TRUE(use);
  EXPECT_EQ(use->holds, totals->holds) << "the account's count and the node's differ";
  auto page = db.List("account:a", std::nullopt, 1'000'000);
  ASSERT_TRUE(page);
  ASSERT_EQ(page->rows.size(), totals->holds);
  for (const auto& row : page->rows) {
    EXPECT_EQ(row.byte_length, kLength);
    auto blob = db.Blob(row.blob_id);
    ASSERT_TRUE(blob && *blob);
    EXPECT_EQ((*blob)->chunk_count, 1u);
    EXPECT_EQ((*blob)->state, row.state);
  }
  const std::string text = "after";
  EXPECT_EQ(Refusal(Ask("account:a", BlobId::Of(std::vector<uint8_t>(text.begin(), text.end())), kLength)),
            HoldRefusal::kNone)
      << "the next start holds on";
#endif
}
