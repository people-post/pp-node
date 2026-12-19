#pragma once

#include "core/crypto/blob/BlobId.h"

#include "common/Error.h"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::store {
using namespace ::pp::core;

/**
 * Each blob's bytes and its tree's leaves on disk (projects/store ST015): `<dir>/<2 characters>/<id>.data` and
 * `.leaves` under `<profile dir>/store/blobs/`, the folders 0700 and the files 0600. A chunk is written at its place,
 * its leaf hash beside it, and both synced before WriteChunk returns: a chunk StoreDb records is on disk. Files are
 * made by the first chunk (a held blob without a chunk has none); a blob's files go after its row (StoreDb::TakeUnheld),
 * and files without a row are an earlier run's, deleted at start (StoreSweeper).
 *
 * The id (DESIGN § 3, § 8): PutChecked takes a chunk only once it checks against the id with its proof (core's
 * CheckBlobChunk, pp-specs STORE.md § Checking one chunk); ReadProven serves a chunk only once its bytes hash to the
 * kept leaf, with its proof from the kept leaves, whose tree is checked against the id the first time the blob is read
 * after a start. Writes go one at a time (Writes()); reads may run beside them.
 */
class BlobFiles {
public:
  static Roe<std::unique_ptr<BlobFiles>> Open(const std::string& dir);

  /**
   * Checks chunk `index` against `id` with its audit path `path`, then writes it (WriteChunk): kOk when written, else
   * why it does not check (nothing written).
   */
  Roe<BlobChunkCheck> PutChecked(const BlobId& id, uint64_t byte_length, uint64_t index, std::span<const uint8_t> chunk,
                                 std::span<const BlobHash> path);

  /** A chunk as served: its bytes and its audit path. */
  struct ProvenChunk {
    std::vector<uint8_t> bytes;
    std::vector<BlobHash> path;
  };
  /** Why a chunk can't be served. */
  enum class ReadVerdict : uint8_t {
    kOk,
    /** Its bytes no longer hash to the kept leaf (a lost chunk: damaged, DESIGN § 8). */
    kChunkLost,
    /** The kept leaves don't make the id (the tree is rebuilt from the bytes, step 5). */
    kTreeLost,
  };
  struct ReadResult {
    ReadVerdict verdict = ReadVerdict::kOk;
    /** kOk: the chunk. */
    ProvenChunk chunk;
  };
  /** Chunk `index` of a whole (or damaged) blob, checked as served. */
  Roe<ReadResult> ReadProven(const BlobId& id, uint64_t byte_length, uint64_t index);
  /** Whether the kept leaves make `id` (once per blob after a start; remembered while true). */
  Roe<bool> TreeMatches(const BlobId& id, uint64_t byte_length);
  /** The same, read again from the disk (the scrub's: nothing cached or remembered counts). */
  Roe<bool> RecheckTree(const BlobId& id, uint64_t byte_length);
  /** Replaces the blob's kept leaves (a tree rebuilt from its bytes), synced. */
  Roe<void> WriteLeaves(const BlobId& id, uint64_t byte_length, std::span<const BlobHash> leaves);

  /**
   * Held by whoever changes a blob's chunks, leaves or record: a put's chunk until it is recorded, the scrub and a read
   * while they confirm a loss and record it. One at a time, so a repair and a loss found at once can't cross.
   */
  std::mutex& Writes() { return writes_; }

  /** Writes chunk `index` of a blob of `byte_length` bytes (exactly its size) and its leaf hash; syncs both. */
  Roe<void> WriteChunk(const BlobId& id, uint64_t byte_length, uint64_t index, std::span<const uint8_t> chunk,
                       const BlobHash& leaf);
  /** Chunk `index`'s bytes as on disk. */
  Roe<std::vector<uint8_t>> ReadChunk(const BlobId& id, uint64_t byte_length, uint64_t index) const;
  /** The leaf hashes of every chunk as kept (a chunk never written reads as zeros). */
  Roe<std::vector<BlobHash>> ReadLeaves(const BlobId& id, uint64_t byte_length) const;
  /** Deletes the blob's files (none: nothing to do). */
  Roe<void> Remove(const BlobId& id);
  /** The ids of every blob with a file. */
  Roe<std::vector<BlobId>> List() const;
  /** Free bytes on the folder's disk for this user; none when it can't be read. */
  std::optional<uint64_t> FreeBytes() const;

  const std::string& Dir() const { return dir_; }

private:
  explicit BlobFiles(std::string dir) : dir_(std::move(dir)) {}
  std::string PathOf(const BlobId& id, const char* suffix) const;
  /** The kept leaves, from a few blobs' cache or the file. */
  Roe<std::shared_ptr<const std::vector<BlobHash>>> LeavesOf(const BlobId& id, uint64_t byte_length);
  void Forget(const BlobId& id);

  /** The leaves of the blobs read last (a get reads a blob's chunks one after another). */
  static constexpr size_t kCachedTrees = 8;

  std::string dir_;
  std::mutex writes_;
  std::mutex mu_;
  std::map<BlobId, std::shared_ptr<const std::vector<BlobHash>>> trees_;
  std::vector<BlobId> tree_order_;
  /** Blobs whose kept leaves were checked against their id since the start. */
  std::set<BlobId> verified_;
};

} // namespace pp::node::store
