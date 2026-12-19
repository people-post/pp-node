#pragma once

#include "node/store/BlobFiles.h"
#include "node/store/StoreDb.h"

#include <cstdint>
#include <memory>
#include "node/Names.h"

namespace pp::node::store {
using namespace ::pp::core;

/**
 * Reads every blob the store keeps back against its id (projects/store ST014, DESIGN § 8): each complete or damaged
 * blob's tree, then each chunk it has against its kept leaf. A cycle reads all of them once, a run at a time, where the
 * last run got to (kept in StoreDb, so a restart resumes); a cycle begins once the last one began `cycle_ms` ago. A
 * chunk that no longer matches is marked missing: the blob is damaged to its holders, and any of them repairs it with
 * a put. A tree that no longer matches the id is rebuilt from the bytes. The caller paces it (`node.store.
 * scrub_bytes_per_s`) on a worker at low priority. Not thread-safe: one run at a time.
 */
class StoreScrubber {
public:
  StoreScrubber(std::shared_ptr<StoreDb> db, std::shared_ptr<BlobFiles> files)
      : db_(std::move(db)), files_(std::move(files)) {}

  struct Counts {
    uint64_t bytes_read = 0;
    uint64_t chunks_checked = 0;
    /** Chunks that no longer matched, marked missing. */
    uint64_t chunks_lost = 0;
    /** Trees rebuilt from their bytes. */
    uint64_t trees_rebuilt = 0;
    /** This run ended a cycle. */
    bool cycle_done = false;
    /** Nothing to do: the last cycle began less than `cycle_ms` ago. */
    bool idle = false;
  };
  /** Reads about `budget_bytes` (whole chunks; at least one) from where the last run stopped. */
  Roe<Counts> Run(uint64_t budget_bytes, int64_t cycle_ms);

  // What a read finds and the endpoint shares.

  /**
   * Chunk `index` failed against its kept leaf: read again under the writers' lock, and when it still fails, marked
   * missing (StoreDb::ChunkLost). True when it was lost; false when a put repaired it meanwhile.
   */
  static Roe<bool> ConfirmLost(StoreDb& db, BlobFiles& files, const BlobId& id, uint64_t byte_length, uint64_t index);

  /** What checking a blob's tree did. */
  struct TreeCheck {
    /** The kept leaves make the id (as they were, or as rebuilt). */
    bool matches = false;
    bool rebuilt = false;
    /** Chunks marked missing: their bytes don't make the leaf kept for them, and the tree can't be rebuilt. */
    uint64_t lost = 0;
    uint64_t bytes_read = 0;
  };
  /**
   * Checks `blob`'s kept leaves against its id from the disk, and when they don't match, rebuilds them from the chunks
   * it has (the leaves of chunks it lacks kept): when the rebuilt tree makes the id, it replaces the kept one; else each
   * chunk whose bytes and kept leaf disagree is marked missing, and a put of it brings its true leaf. Under the writers'
   * lock while it rebuilds.
   */
  static Roe<TreeCheck> CheckTree(StoreDb& db, BlobFiles& files, const BlobRecord& blob);

private:
  std::shared_ptr<StoreDb> db_;
  std::shared_ptr<BlobFiles> files_;
};

} // namespace pp::node::store
