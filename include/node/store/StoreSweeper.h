#pragma once

#include "node/store/BlobFiles.h"
#include "node/store/StoreDb.h"

#include "common/Error.h"

#include <cstdint>
#include <functional>
#include <string>
#include "node/Names.h"

namespace pp::node::store {
using namespace ::pp::core;

/** What the relay role says of an account (the store's narrow question to it, DESIGN § 2). */
using StandingOf = std::function<RelayStanding(const std::string& account_id)>;

/**
 * The store's upkeep (projects/store DESIGN § 2, § 5): ends holds past their time and pending holds without progress,
 * settles every account's standing (grace started, spent, ended), deletes the blobs nobody holds (their row, then their
 * files) and the read counts of past days. At start, it deletes the files of blobs without a row: what a crash left
 * between a row's deletion and its files'.
 */
class StoreSweeper {
public:
  StoreSweeper(StoreDb& db, BlobFiles& files, StandingOf standing)
      : db_(db), files_(files), standing_(std::move(standing)) {}

  struct Counts {
    int64_t holds_ended = 0;
    int64_t accounts_settled = 0;
    int64_t blobs_deleted = 0;
  };
  Roe<Counts> Sweep();
  /** Deletes the files of blobs StoreDb has no row for; how many blobs. */
  Roe<int64_t> SweepOrphans();

private:
  StoreDb& db_;
  BlobFiles& files_;
  StandingOf standing_;
};

} // namespace pp::node::store
