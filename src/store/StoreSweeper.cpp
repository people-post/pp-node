#include "node/store/StoreSweeper.h"

#include <algorithm>

namespace pp::node::store {
using namespace ::pp::core;

Roe<StoreSweeper::Counts> StoreSweeper::Sweep() {
  Counts counts;
  auto due = db_.EndDue();
  if (!due) {
    return due.error();
  }
  counts.holds_ended = due->holds;
  auto accounts = db_.Accounts();
  if (!accounts) {
    return accounts.error();
  }
  for (const std::string& account : *accounts) {
    const RelayStanding says = standing_ ? standing_(account) : RelayStanding::kNotActive;
    if (auto settled = db_.Settle(account, says); !settled) {
      return settled.error();
    }
    ++counts.accounts_settled;
  }
  auto unheld = db_.TakeUnheld();
  if (!unheld) {
    return unheld.error();
  }
  for (const BlobId& id : *unheld) {
    if (auto removed = files_.Remove(id); !removed) {
      return removed.error(); // its row is gone: the next start's orphan sweep takes the files
    }
  }
  counts.blobs_deleted = static_cast<int64_t>(unheld->size());
  if (auto dropped = db_.DropOldReads(); !dropped) {
    return dropped.error();
  }
  return counts;
}

Roe<int64_t> StoreSweeper::SweepOrphans() {
  auto known = db_.BlobIds();
  if (!known) {
    return known.error();
  }
  auto on_disk = files_.List();
  if (!on_disk) {
    return on_disk.error();
  }
  int64_t removed = 0;
  for (const BlobId& id : *on_disk) {
    if (std::binary_search(known->begin(), known->end(), id)) {
      continue;
    }
    if (auto r = files_.Remove(id); !r) {
      return r.error();
    }
    ++removed;
  }
  return removed;
}

} // namespace pp::node::store
