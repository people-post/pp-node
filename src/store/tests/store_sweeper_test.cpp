#include "node/store/StoreSweeper.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "node/Names.h"

namespace pp::core {}
using namespace ::pp::core;
using namespace pp::node::store;

namespace {

constexpr int64_t kDay = 24LL * 3600 * 1000;

std::vector<uint8_t> Bytes(size_t size, uint8_t fill) {
  return std::vector<uint8_t>(size, fill);
}

class StoreSweeperTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("pp-store-sweeper-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Open();
  }
  void TearDown() override {
    sweeper_.reset();
    db_.reset();
    files_.reset();
    std::filesystem::remove_all(dir_);
  }

  void Open() {
    sweeper_.reset();
    db_.reset();
    files_.reset();
    StoreDb::Options options;
    options.clock = [this] { return now_; };
    auto db = StoreDb::Open(dir_.string(), std::move(options));
    ASSERT_TRUE(db) << db.error().message;
    db_ = std::move(*db);
    auto files = BlobFiles::Open((dir_ / "blobs").string());
    ASSERT_TRUE(files) << files.error().message;
    files_ = std::move(*files);
    sweeper_ = std::make_unique<StoreSweeper>(*db_, *files_, [this](const std::string& account) {
      const auto it = standing_.find(account);
      return it == standing_.end() ? RelayStanding::kNotActive : it->second;
    });
  }

  /** A whole blob of `size` bytes of `fill`, held by `account`. */
  BlobId Put(const std::string& account, size_t size, uint8_t fill, int64_t until = 0) {
    const auto bytes = Bytes(size, fill);
    const BlobId id = BlobId::Of(bytes);
    HoldAsk ask;
    ask.account_id = account;
    ask.blob_id = id;
    ask.byte_length = size;
    ask.until = until;
    auto held = db_->Hold(ask);
    EXPECT_TRUE(held && held->refusal == HoldRefusal::kNone);
    EXPECT_TRUE(files_->WriteChunk(id, size, 0, bytes, BlobLeafHash(bytes)));
    EXPECT_TRUE(db_->ChunkLanded(id, 0));
    return id;
  }

  std::filesystem::path dir_;
  int64_t now_ = 1'764'201'600'000;
  std::map<std::string, RelayStanding> standing_;
  std::unique_ptr<StoreDb> db_;
  std::unique_ptr<BlobFiles> files_;
  std::unique_ptr<StoreSweeper> sweeper_;
};

TEST_F(StoreSweeperTest, BlobsNobodyHoldsGoWithTheirFiles) {
  standing_["alice"] = RelayStanding::kActive;
  const BlobId short_lived = Put("alice", 10, 1, now_ + kDay);
  const BlobId kept = Put("alice", 11, 2);
  now_ += kDay;
  auto counts = sweeper_->Sweep();
  ASSERT_TRUE(counts) << counts.error().message;
  EXPECT_EQ(counts->holds_ended, 1);
  EXPECT_EQ(counts->blobs_deleted, 1);
  auto listed = files_->List();
  ASSERT_TRUE(listed);
  EXPECT_EQ(*listed, std::vector<BlobId>{kept});
  EXPECT_FALSE(*db_->Blob(short_lived));
}

TEST_F(StoreSweeperTest, StandingIsSettledForEveryAccount) {
  standing_["alice"] = RelayStanding::kActive;
  standing_["bob"] = RelayStanding::kActive;
  standing_["carol"] = RelayStanding::kAdmitted;
  Put("alice", 10, 1);
  const BlobId bobs = Put("bob", 11, 2);
  Put("carol", 12, 3);
  ASSERT_TRUE(sweeper_->Sweep());
  standing_["bob"] = RelayStanding::kNotActive;   // stopped: a grace
  standing_["carol"] = RelayStanding::kNotActive; // a payment never final: none
  auto counts = sweeper_->Sweep();
  ASSERT_TRUE(counts);
  EXPECT_EQ(counts->accounts_settled, 3);
  EXPECT_EQ(counts->blobs_deleted, 1); // carol's: no grace
  EXPECT_TRUE(*db_->Holds("bob", bobs));
  now_ += 30 * kDay;
  counts = sweeper_->Sweep();
  ASSERT_TRUE(counts);
  EXPECT_EQ(counts->blobs_deleted, 1); // bob's grace ended
  auto totals = db_->Totals();
  ASSERT_TRUE(totals);
  EXPECT_EQ(totals->blobs, 1u);
}

TEST_F(StoreSweeperTest, FilesWithoutARowAreAnEarlierRunsAndGoAtStart) {
  standing_["alice"] = RelayStanding::kActive;
  const BlobId kept = Put("alice", 10, 1);
  // A crash after a row's deletion, before its files': files with no row.
  const auto orphan_bytes = Bytes(20, 9);
  const BlobId orphan = BlobId::Of(orphan_bytes);
  ASSERT_TRUE(files_->WriteChunk(orphan, 20, 0, orphan_bytes, BlobLeafHash(orphan_bytes)));
  Open();
  auto removed = sweeper_->SweepOrphans();
  ASSERT_TRUE(removed) << removed.error().message;
  EXPECT_EQ(*removed, 1);
  auto listed = files_->List();
  ASSERT_TRUE(listed);
  EXPECT_EQ(*listed, std::vector<BlobId>{kept});
}

} // namespace
