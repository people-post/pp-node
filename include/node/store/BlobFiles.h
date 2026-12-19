#pragma once

#include "core/crypto/blob/BlobId.h"

#include "common/Error.h"

#include <cstdint>
#include <memory>
#include <optional>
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
 * and files without a row are an earlier run's, deleted at start (StoreSweeper). Not thread-safe per blob: the
 * endpoint writes a blob's chunks one at a time.
 */
class BlobFiles {
public:
  static Roe<std::unique_ptr<BlobFiles>> Open(const std::string& dir);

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

  std::string dir_;
};

} // namespace pp::node::store
