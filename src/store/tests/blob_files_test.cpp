#include "node/store/BlobFiles.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

#include "node/Names.h"

namespace pp::core {}
using namespace ::pp::core;
using pp::node::store::BlobFiles;

namespace {

constexpr uint64_t kMiB = 1024 * 1024;

class BlobFilesTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("pp-blob-files-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())) / "blobs";
    auto opened = BlobFiles::Open(dir_.string());
    ASSERT_TRUE(opened) << opened.error().message;
    files_ = std::move(*opened);
  }
  void TearDown() override {
    files_.reset();
    std::filesystem::remove_all(dir_.parent_path());
  }

  std::filesystem::path dir_;
  std::unique_ptr<BlobFiles> files_;
};

std::vector<uint8_t> Bytes(size_t size, uint8_t fill) {
  return std::vector<uint8_t>(size, fill);
}

TEST_F(BlobFilesTest, ChunksLandInAnyOrderAndReadBack) {
  const uint64_t length = 2 * kMiB + 7;
  std::vector<uint8_t> whole;
  for (const int n : {1, 2, 3}) {
    const auto fill = static_cast<uint8_t>(n);
    const auto chunk = Bytes(fill == 3 ? 7 : kMiB, fill);
    whole.insert(whole.end(), chunk.begin(), chunk.end());
  }
  const BlobTree tree = [&] {
    BlobIdBuilder builder;
    builder.Update(whole);
    return builder.Finish();
  }();
  const BlobId id = tree.id();
  for (uint64_t index : {2u, 0u, 1u}) {
    const auto chunk = Bytes(BlobChunkSize(length, index), static_cast<uint8_t>(index + 1));
    ASSERT_TRUE(files_->WriteChunk(id, length, index, chunk, BlobLeafHash(chunk)));
  }
  for (uint64_t index = 0; index < 3; ++index) {
    auto read = files_->ReadChunk(id, length, index);
    ASSERT_TRUE(read) << read.error().message;
    EXPECT_EQ(*read, Bytes(BlobChunkSize(length, index), static_cast<uint8_t>(index + 1)));
  }
  auto leaves = files_->ReadLeaves(id, length);
  ASSERT_TRUE(leaves);
  EXPECT_EQ(*leaves, tree.leaves());

  // A chunk of the wrong size, or past the blob, is not written.
  EXPECT_FALSE(files_->WriteChunk(id, length, 2, Bytes(8, 0), BlobHash{}));
  EXPECT_FALSE(files_->WriteChunk(id, length, 3, Bytes(1, 0), BlobHash{}));
}

TEST_F(BlobFilesTest, ListAndRemove) {
  const BlobId a = BlobId::Of(Bytes(3, 1));
  const BlobId b = BlobId::Of(Bytes(4, 1));
  ASSERT_TRUE(files_->WriteChunk(a, 3, 0, Bytes(3, 1), BlobLeafHash(Bytes(3, 1))));
  ASSERT_TRUE(files_->WriteChunk(b, 4, 0, Bytes(4, 1), BlobLeafHash(Bytes(4, 1))));
  auto listed = files_->List();
  ASSERT_TRUE(listed);
  std::vector<BlobId> expected{a, b};
  std::sort(expected.begin(), expected.end());
  EXPECT_EQ(*listed, expected);
  ASSERT_TRUE(files_->Remove(a));
  ASSERT_TRUE(files_->Remove(a)); // gone already: nothing to do
  listed = files_->List();
  ASSERT_TRUE(listed);
  EXPECT_EQ(*listed, std::vector<BlobId>{b});
  EXPECT_FALSE(files_->ReadChunk(a, 3, 0));
  EXPECT_TRUE(files_->FreeBytes().has_value());
}

TEST_F(BlobFilesTest, LeavesOfChunksNeverWrittenReadAsZero) {
  const BlobId id = BlobId::Of(Bytes(10, 1));
  auto leaves = files_->ReadLeaves(id, 3 * kMiB);
  ASSERT_TRUE(leaves);
  EXPECT_EQ(leaves->size(), 3u);
  EXPECT_EQ((*leaves)[0], BlobHash{});
}

} // namespace
