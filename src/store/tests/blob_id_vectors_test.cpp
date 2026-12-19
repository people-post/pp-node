// pp-specs' store vectors (vectors/node_relay_vectors.json § store, at the pinned tag): the store takes each vector
// chunk with its path, refuses each refused proof for its reason, and serves every chunk with the vector's path.
#include "node/store/BlobFiles.h"

#include "common/ValueJson.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "node/Names.h"

namespace pp::core {}
using namespace ::pp::core;
using pp::common::Array;
using pp::common::Object;
using pp::node::store::BlobFiles;

namespace {

Object Vectors() {
  std::ifstream in(PP_STORE_VECTORS_PATH, std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  auto object = TryParseObject(text.str());
  EXPECT_TRUE(object.has_value()) << PP_STORE_VECTORS_PATH;
  const Object* store = object ? object->getObject("store") : nullptr;
  EXPECT_NE(store, nullptr);
  return store ? *store : Object{};
}

std::vector<const Object*> Objects(const Object& parent, const std::string& key) {
  std::vector<const Object*> out;
  if (const Array* array = parent.getArray(key)) {
    for (const auto& element : array->elements) {
      if (const auto* object = std::get_if<pp::common::ObjectPtr>(&element)) {
        out.push_back(object->get());
      }
    }
  }
  return out;
}

std::vector<std::string> Strings(const Object& parent, const std::string& key) {
  std::vector<std::string> out;
  if (const Array* array = parent.getArray(key)) {
    for (const auto& element : array->elements) {
      if (const auto* text = std::get_if<std::string>(&element)) {
        out.push_back(*text);
      }
    }
  }
  return out;
}

std::vector<uint8_t> Hex(const std::string& hex) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    out.push_back(static_cast<uint8_t>(std::stoi(hex.substr(i, 2), nullptr, 16)));
  }
  return out;
}

/** "byte k of a vector blob is k mod 251". */
std::vector<uint8_t> VectorBytes(uint64_t from, uint64_t length) {
  std::vector<uint8_t> bytes(length);
  for (uint64_t k = 0; k < length; ++k) {
    bytes[k] = static_cast<uint8_t>((from + k) % 251);
  }
  return bytes;
}

const std::map<std::string, BlobChunkCheck> kVerdicts = {
    {"ok", BlobChunkCheck::kOk},
    {"unknown_scheme", BlobChunkCheck::kUnknownScheme},
    {"index_out_of_range", BlobChunkCheck::kIndexOutOfRange},
    {"wrong_size", BlobChunkCheck::kWrongSize},
    {"wrong_path_length", BlobChunkCheck::kWrongPathLength},
    {"mismatch", BlobChunkCheck::kMismatch},
};

class BlobIdVectorsTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("pp-blob-vectors-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    auto opened = BlobFiles::Open(dir_.string());
    ASSERT_TRUE(opened) << opened.error().message;
    files_ = std::move(*opened);
    vectors_ = Vectors();
  }
  void TearDown() override {
    files_.reset();
    std::filesystem::remove_all(dir_);
  }

  std::filesystem::path dir_;
  std::unique_ptr<BlobFiles> files_;
  Object vectors_;
};

TEST_F(BlobIdVectorsTest, TheIdsAreTheVectors) {
  const auto blobs = Objects(vectors_, "blob_ids");
  ASSERT_GE(blobs.size(), 6u);
  for (const Object* blob : blobs) {
    const uint64_t length = blob->getNonNegInt("byte_length").value_or(0);
    const auto id = BlobId::Parse(blob->getString("id").value_or(""));
    ASSERT_TRUE(id) << blob->getString("name").value_or("");
    EXPECT_EQ(BlobId::Of(VectorBytes(0, length)), *id) << blob->getString("name").value_or("");
  }
}

TEST_F(BlobIdVectorsTest, EveryChunkLandsWithItsPathInAnyOrderAndIsServedWithIt) {
  const Object* proofs = vectors_.getObject("proofs");
  ASSERT_NE(proofs, nullptr);
  const auto id = BlobId::Parse(proofs->getString("id").value_or(""));
  ASSERT_TRUE(id);
  uint64_t length = 0;
  for (const Object* blob : Objects(vectors_, "blob_ids")) {
    if (blob->getString("name") == proofs->getString("blob")) {
      length = blob->getNonNegInt("byte_length").value_or(0);
    }
  }
  ASSERT_GT(length, 0u);
  auto cases = Objects(*proofs, "cases");
  ASSERT_EQ(cases.size(), BlobChunkCount(length));
  std::reverse(cases.begin(), cases.end()); // any order
  for (const Object* c : cases) {
    const uint64_t index = c->getNonNegInt("index").value_or(0);
    const auto path = ReadBlobProof(Strings(*c, "path"));
    ASSERT_TRUE(path);
    const auto chunk = VectorBytes(index * kBlobChunkBytes, BlobChunkSize(length, index));
    EXPECT_EQ(BlobLeafHash(chunk), [&] {
      BlobHash h{};
      const auto raw = Hex(c->getString("leaf_hex").value_or(""));
      std::copy(raw.begin(), raw.end(), h.begin());
      return h;
    }());
    auto put = files_->PutChecked(*id, length, index, chunk, *path);
    ASSERT_TRUE(put) << put.error().message;
    EXPECT_EQ(*put, BlobChunkCheck::kOk) << "chunk " << index;
  }
  auto matches = files_->TreeMatches(*id, length);
  ASSERT_TRUE(matches);
  EXPECT_TRUE(*matches);
  for (const Object* c : cases) {
    const uint64_t index = c->getNonNegInt("index").value_or(0);
    auto read = files_->ReadProven(*id, length, index);
    ASSERT_TRUE(read) << read.error().message;
    ASSERT_EQ(read->verdict, BlobFiles::ReadVerdict::kOk);
    EXPECT_EQ(read->chunk.bytes, VectorBytes(index * kBlobChunkBytes, BlobChunkSize(length, index)));
    EXPECT_EQ(BlobProofText(read->chunk.path), Strings(*c, "path")) << "chunk " << index;
  }
}

TEST_F(BlobIdVectorsTest, RefusedProofsAreRefusedForTheirReasonAndNothingIsWritten) {
  const auto refused = Objects(vectors_, "refused_proofs");
  ASSERT_FALSE(refused.empty());
  for (const Object* r : refused) {
    const std::string name = r->getString("name").value_or("");
    const auto raw = Hex(r->getString("id_hex").value_or(""));
    const auto id = BlobId::FromRaw(raw);
    ASSERT_TRUE(id) << name;
    const auto path = ReadBlobProof(Strings(*r, "path"));
    ASSERT_TRUE(path) << name;
    const auto chunk =
        VectorBytes(r->getNonNegInt("chunk_from").value_or(0), r->getNonNegInt("chunk_length").value_or(0));
    const auto verdict = kVerdicts.find(r->getString("verdict").value_or(""));
    ASSERT_NE(verdict, kVerdicts.end()) << name;
    auto put = files_->PutChecked(*id, r->getNonNegInt("byte_length").value_or(0), r->getNonNegInt("index").value_or(0),
                                  chunk, *path);
    ASSERT_TRUE(put) << name << ": " << put.error().message;
    EXPECT_EQ(*put, verdict->second) << name;
  }
  auto listed = files_->List();
  ASSERT_TRUE(listed);
  EXPECT_TRUE(listed->empty());
}

TEST_F(BlobIdVectorsTest, AChunkChangedOnDiskIsNotServed) {
  const auto bytes = VectorBytes(0, 2 * kBlobChunkBytes);
  BlobIdBuilder builder;
  builder.Update(bytes);
  const BlobTree tree = builder.Finish();
  for (uint64_t index = 0; index < 2; ++index) {
    const std::span<const uint8_t> chunk(bytes.data() + index * kBlobChunkBytes, kBlobChunkBytes);
    ASSERT_TRUE(files_->PutChecked(tree.id(), bytes.size(), index, chunk, tree.ProofOf(index)));
  }
  // Chunk 1's bytes, flipped behind the store's back: its leaf no longer matches.
  auto flipped = VectorBytes(kBlobChunkBytes, kBlobChunkBytes);
  flipped[5] ^= 0x01;
  ASSERT_TRUE(files_->WriteChunk(tree.id(), bytes.size(), 1, flipped, tree.leaves()[1]));
  auto read = files_->ReadProven(tree.id(), bytes.size(), 1);
  ASSERT_TRUE(read);
  EXPECT_EQ(read->verdict, BlobFiles::ReadVerdict::kChunkLost);
  read = files_->ReadProven(tree.id(), bytes.size(), 0);
  ASSERT_TRUE(read);
  EXPECT_EQ(read->verdict, BlobFiles::ReadVerdict::kOk);

  // A leaf changed: the tree no longer makes the id, once a restart forgets it was checked.
  ASSERT_TRUE(files_->WriteChunk(tree.id(), bytes.size(), 1, flipped, BlobLeafHash(flipped)));
  auto reopened = BlobFiles::Open(dir_.string());
  ASSERT_TRUE(reopened);
  read = (*reopened)->ReadProven(tree.id(), bytes.size(), 0);
  ASSERT_TRUE(read);
  EXPECT_EQ(read->verdict, BlobFiles::ReadVerdict::kTreeLost);
}

} // namespace
