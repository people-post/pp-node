// Keeping the bytes true (projects/store ST014, DESIGN § 8): the scrubber reads every blob back against its id, finds
// a flipped chunk and marks it missing (the blob damaged to its holders), rebuilds a tree whose leaves file was
// damaged, resumes a cycle where it stopped (also after a restart) and starts the next one a cycle later.
#include "node/store/StoreScrubber.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#include "node/Names.h"

namespace pp::core {}
using namespace ::pp::core;
using namespace pp::node::store;
namespace fs = std::filesystem;

namespace {

constexpr int64_t kDay = 24LL * 3600 * 1000;
constexpr uint64_t kMiB = 1024 * 1024;

std::vector<uint8_t> BlobBytes(const uint64_t length, const uint8_t salt) {
  std::vector<uint8_t> bytes(length);
  for (uint64_t k = 0; k < length; ++k) {
    bytes[k] = static_cast<uint8_t>(k % 251 + salt);
  }
  return bytes;
}

class StoreScrubberTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() /
           ("pp-store-scrubber-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Open();
  }
  void TearDown() override {
    db_.reset();
    files_.reset();
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }
  /** Opens (again: a restart) the store's state and files. */
  void Open() {
    db_.reset();
    StoreDb::Options options;
    options.clock = [this] { return now_; };
    auto db = StoreDb::Open(dir_.string(), std::move(options));
    ASSERT_TRUE(db) << db.error().message;
    db_ = std::shared_ptr<StoreDb>(std::move(*db));
    auto files = BlobFiles::Open((dir_ / "blobs").string());
    ASSERT_TRUE(files);
    files_ = std::shared_ptr<BlobFiles>(std::move(*files));
    scrubber_ = std::make_unique<StoreScrubber>(db_, files_);
  }

  /** A blob held by "acct" and put whole: its tree. */
  BlobTree Kept(const std::vector<uint8_t>& bytes) {
    BlobIdBuilder builder;
    builder.Update(bytes);
    BlobTree tree = builder.Finish();
    HoldAsk ask;
    ask.account_id = "acct";
    ask.blob_id = tree.id();
    ask.byte_length = bytes.size();
    ask.until = now_ + kDay;
    auto held = db_->Hold(ask);
    EXPECT_TRUE(held && held->refusal == HoldRefusal::kNone);
    for (uint64_t k = 0; k < tree.chunk_count(); ++k) {
      Put(tree, bytes, k);
    }
    return tree;
  }
  void Put(const BlobTree& tree, const std::vector<uint8_t>& bytes, const uint64_t k) {
    const uint64_t from = k * kBlobChunkBytes;
    const std::span<const uint8_t> chunk(bytes.data() + from, BlobChunkSize(bytes.size(), k));
    auto put = files_->PutChecked(tree.id(), bytes.size(), k, chunk, tree.ProofOf(k));
    ASSERT_TRUE(put && *put == BlobChunkCheck::kOk);
    ASSERT_TRUE(db_->ChunkLanded(tree.id(), k));
  }

  /** Flips one byte at `offset` of the blob's `suffix` file, as a disk might. */
  void Flip(const BlobId& id, const char* suffix, const uint64_t offset) {
    const std::string text = id.ToString().substr(kBlobIdPrefix.size());
    const fs::path path = fs::path(files_->Dir()) / text.substr(0, 2) / (text + suffix);
    std::FILE* f = std::fopen(path.string().c_str(), "r+b");
    ASSERT_NE(f, nullptr) << path;
    ASSERT_EQ(std::fseek(f, static_cast<long>(offset), SEEK_SET), 0);
    const int c = std::fgetc(f);
    ASSERT_NE(c, EOF);
    ASSERT_EQ(std::fseek(f, static_cast<long>(offset), SEEK_SET), 0);
    std::fputc(c ^ 0x01, f);
    std::fclose(f);
  }

  BlobRecord Record(const BlobId& id) {
    auto blob = db_->Blob(id);
    EXPECT_TRUE(blob && *blob);
    return blob && *blob ? **blob : BlobRecord{};
  }

  StoreScrubber::Counts Run(const uint64_t budget = uint64_t{1} << 40) {
    auto counts = scrubber_->Run(budget, 30 * kDay);
    EXPECT_TRUE(counts) << counts.error().message;
    return counts ? *counts : StoreScrubber::Counts{};
  }

  fs::path dir_;
  int64_t now_ = 1796169600000;
  std::shared_ptr<StoreDb> db_;
  std::shared_ptr<BlobFiles> files_;
  std::unique_ptr<StoreScrubber> scrubber_;
};

TEST_F(StoreScrubberTest, AFlippedChunkIsFoundToldAndRepaired) {
  const auto bytes = BlobBytes(2 * kMiB + 100, 3);
  const BlobTree tree = Kept(bytes);
  Flip(tree.id(), ".data", kBlobChunkBytes + 12345);

  const auto counts = Run();
  EXPECT_TRUE(counts.cycle_done);
  EXPECT_EQ(counts.chunks_checked, 3u);
  EXPECT_EQ(counts.chunks_lost, 1u);
  EXPECT_EQ(Record(tree.id()).state, StoreState::kDamaged);
  EXPECT_FALSE(Record(tree.id()).Has(1));

  // Told: the holder's list says damaged, with what is missing.
  auto page = db_->List("acct", std::nullopt, 10);
  ASSERT_TRUE(page);
  ASSERT_EQ(page->rows.size(), 1u);
  EXPECT_EQ(page->rows[0].state, StoreState::kDamaged);
  EXPECT_EQ(page->rows[0].need_count, std::optional<uint64_t>(1));

  // Repaired by a put of what `need` lists: complete again, and reads true.
  Put(tree, bytes, 1);
  EXPECT_EQ(Record(tree.id()).state, StoreState::kComplete);
  auto read = files_->ReadProven(tree.id(), bytes.size(), 1);
  ASSERT_TRUE(read);
  EXPECT_EQ(read->verdict, BlobFiles::ReadVerdict::kOk);

  // The cycle is done: idle until a cycle after it began, then all read again, nothing lost.
  EXPECT_TRUE(Run().idle);
  now_ += 30 * kDay;
  const auto next = Run();
  EXPECT_FALSE(next.idle);
  EXPECT_EQ(next.chunks_checked, 3u);
  EXPECT_EQ(next.chunks_lost, 0u);
}

TEST_F(StoreScrubberTest, ADamagedTreeIsRebuiltFromTheBytes) {
  const auto bytes = BlobBytes(3 * kMiB, 5);
  const BlobTree tree = Kept(bytes);
  Flip(tree.id(), ".leaves", 32 + 7); // chunk 1's kept leaf

  const auto counts = Run();
  EXPECT_EQ(counts.trees_rebuilt, 1u);
  EXPECT_EQ(counts.chunks_lost, 0u);
  EXPECT_EQ(Record(tree.id()).state, StoreState::kComplete);
  auto matches = files_->RecheckTree(tree.id(), bytes.size());
  ASSERT_TRUE(matches);
  EXPECT_TRUE(*matches);
}

TEST_F(StoreScrubberTest, WhenNeitherTheTreeNorTheBytesMakeTheIdTheChunksThatDisagreeAreMissing) {
  const auto bytes = BlobBytes(3 * kMiB, 9);
  const BlobTree tree = Kept(bytes);
  Flip(tree.id(), ".leaves", 32 + 7);            // chunk 1's leaf
  Flip(tree.id(), ".data", 2 * kBlobChunkBytes); // chunk 2's bytes

  const auto counts = Run();
  EXPECT_EQ(counts.trees_rebuilt, 0u);
  EXPECT_EQ(counts.chunks_lost, 2u) << "chunk 1's bytes are true, but nothing tells which of the two is";
  const BlobRecord record = Record(tree.id());
  EXPECT_EQ(record.state, StoreState::kDamaged);
  EXPECT_TRUE(record.Has(0));

  // A put of each brings its true leaf with its proof: the tree makes the id again.
  Put(tree, bytes, 1);
  Put(tree, bytes, 2);
  EXPECT_EQ(Record(tree.id()).state, StoreState::kComplete);
  auto matches = files_->RecheckTree(tree.id(), bytes.size());
  ASSERT_TRUE(matches);
  EXPECT_TRUE(*matches);
}

TEST_F(StoreScrubberTest, ACycleResumesWhereItStoppedAcrossARestart) {
  const BlobTree a = Kept(BlobBytes(2 * kMiB, 1));
  const BlobTree b = Kept(BlobBytes(kMiB + 1, 2));
  const uint64_t chunks = a.chunk_count() + b.chunk_count(); // 4

  uint64_t checked = 0;
  auto first = Run(1); // one chunk a run
  EXPECT_EQ(first.chunks_checked, 1u);
  EXPECT_FALSE(first.cycle_done);
  checked += first.chunks_checked;
  Open(); // a restart: the place is kept
  for (int runs = 0; runs < 10 && checked < chunks; ++runs) {
    const auto counts = Run(1);
    EXPECT_EQ(counts.chunks_checked, 1u);
    checked += counts.chunks_checked;
  }
  EXPECT_EQ(checked, chunks) << "each chunk once";
  EXPECT_TRUE(Run(1).cycle_done);
  EXPECT_TRUE(Run(1).idle);
}

} // namespace
