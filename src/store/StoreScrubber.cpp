#include "node/store/StoreScrubber.h"

#include <mutex>
#include <vector>

namespace pp::node::store {
using namespace ::pp::core;

Roe<bool> StoreScrubber::ConfirmLost(StoreDb& db, BlobFiles& files, const BlobId& id, const uint64_t byte_length,
                                     const uint64_t index) {
  const std::lock_guard<std::mutex> lock(files.Writes());
  auto blob = db.Blob(id);
  if (!blob) {
    return blob.error();
  }
  if (!*blob || !(*blob)->Has(index)) {
    return false; // gone, or recorded missing already
  }
  auto read = files.ReadProven(id, byte_length, index);
  if (read && read->verdict != BlobFiles::ReadVerdict::kChunkLost) {
    return false; // whole again (a put landed meanwhile), or a matter of the tree (CheckTree's)
  }
  // Its bytes don't make the kept leaf, or can't be read at all.
  if (auto lost = db.ChunkLost(id, index); !lost) {
    return lost.error();
  }
  return true;
}

Roe<StoreScrubber::TreeCheck> StoreScrubber::CheckTree(StoreDb& db, BlobFiles& files, const BlobRecord& blob) {
  TreeCheck check;
  auto matches = files.RecheckTree(blob.id, blob.byte_length);
  if (!matches) {
    return matches.error();
  }
  if (*matches) {
    check.matches = true;
    return check;
  }
  const std::lock_guard<std::mutex> lock(files.Writes());
  auto now = db.Blob(blob.id); // chunks may have landed since `blob` was read
  if (!now) {
    return now.error();
  }
  if (!*now) {
    return check;
  }
  const BlobRecord& record = **now;
  auto kept = files.ReadLeaves(record.id, record.byte_length);
  if (!kept) {
    return kept.error();
  }
  std::vector<BlobHash> leaves = *kept;
  std::vector<uint64_t> disagree;
  for (uint64_t k = 0; k < record.chunk_count; ++k) {
    if (!record.Has(k)) {
      continue; // its kept leaf stands: a put brings the chunk with its proof
    }
    auto bytes = files.ReadChunk(record.id, record.byte_length, k);
    if (!bytes) {
      disagree.push_back(k); // unreadable: lost whatever the tree
      continue;
    }
    check.bytes_read += bytes->size();
    leaves[k] = BlobLeafHash(*bytes);
    if (leaves[k] != (*kept)[k]) {
      disagree.push_back(k);
    }
  }
  if (BlobId::OfRoot(record.byte_length, BlobRootOf(leaves)) == record.id) {
    if (auto written = files.WriteLeaves(record.id, record.byte_length, leaves); !written) {
      return written.error();
    }
    check.matches = true;
    check.rebuilt = true;
    return check;
  }
  // Neither the kept leaves nor the bytes make the id: the chunks where they disagree are the suspects.
  for (const uint64_t k : disagree) {
    if (auto lost = db.ChunkLost(record.id, k); !lost) {
      return lost.error();
    }
    ++check.lost;
  }
  return check;
}

Roe<StoreScrubber::Counts> StoreScrubber::Run(const uint64_t budget_bytes, const int64_t cycle_ms) {
  Counts counts;
  auto placed = db_->ScrubPlaceNow();
  if (!placed) {
    return placed.error();
  }
  StoreDb::ScrubPlace place = *placed;
  const int64_t now = db_->Now();
  if (place.cycle_started_ms == 0 || place.cycle_done_ms != 0) {
    if (place.cycle_started_ms != 0 && now - place.cycle_started_ms < cycle_ms) {
      counts.idle = true;
      return counts;
    }
    place = StoreDb::ScrubPlace{.cycle_started_ms = now};
  }
  const auto spent = [&] { return counts.bytes_read >= budget_bytes && counts.chunks_checked > 0; };
  while (!spent()) {
    if (!place.blob) {
      auto next = db_->NextToScrub(place.last);
      if (!next) {
        return next.error();
      }
      if (!*next) {
        place.cycle_done_ms = now;
        counts.cycle_done = true;
        break;
      }
      place.blob = *next;
      place.next_chunk = 0;
    }
    auto blob = db_->Blob(*place.blob);
    if (!blob) {
      return blob.error();
    }
    bool readable = *blob && (*blob)->state != StoreState::kPending;
    if (readable && place.next_chunk == 0) {
      auto tree = CheckTree(*db_, *files_, **blob);
      if (!tree) {
        return tree.error();
      }
      counts.bytes_read += tree->bytes_read;
      counts.chunks_lost += tree->lost;
      counts.trees_rebuilt += tree->rebuilt ? 1 : 0;
      readable = tree->matches; // chunks are checked against leaves that make the id, or not at all
      if (readable && (tree->rebuilt || tree->lost > 0)) {
        blob = db_->Blob(*place.blob);
        if (!blob) {
          return blob.error();
        }
        readable = static_cast<bool>(*blob);
      }
    }
    uint64_t k = place.next_chunk;
    if (readable) {
      const BlobRecord& record = **blob;
      for (; k < record.chunk_count && !spent(); ++k) {
        if (!record.Has(k)) {
          continue;
        }
        auto read = files_->ReadProven(record.id, record.byte_length, k);
        counts.bytes_read += BlobChunkSize(record.byte_length, k);
        ++counts.chunks_checked;
        if (read && read->verdict != BlobFiles::ReadVerdict::kChunkLost) {
          continue;
        }
        auto lost = ConfirmLost(*db_, *files_, record.id, record.byte_length, k);
        if (!lost) {
          return lost.error();
        }
        counts.chunks_lost += *lost ? 1 : 0;
      }
      if (k < record.chunk_count) {
        place.next_chunk = k;
        break; // the budget is spent part-way through this blob: the next run goes on from here
      }
    }
    place.last = place.blob;
    place.blob.reset();
    place.next_chunk = 0;
  }
  if (auto kept = db_->SetScrubPlace(place); !kept) {
    return kept.error();
  }
  return counts;
}

} // namespace pp::node::store
