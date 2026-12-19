#pragma once

#include "node/relay/ServiceSettings.h"
#include "node/store/RelayStore.h"
#include "node/store/StoreDb.h"

#include "common/Error.h"
#include "common/Value.h"

#include <cstdint>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::store {
using namespace ::pp::core;

/**
 * The store's settings (projects/store DESIGN § 6): the node config's `node.store` section, each key with a
 * `PP_NODE_STORE_<KEY>` override (environment over file). On by default, but it runs only while the relay role does.
 * Sizes in bytes. The grace is the relay's (`node.relay.grace_days`), not the store's.
 */
struct StoreSettings {
  static constexpr int64_t kMiB = 1024 * 1024;
  static constexpr int64_t kGiB = 1024 * kMiB;
  static constexpr int64_t kTiB = 1024 * kGiB;
  static constexpr int64_t kPiB = 1024 * kTiB;

  /** `enabled`: the relay serves the store. */
  bool enabled = true;
  /** `quota_bytes`, 1 MiB–1 PiB: all of one account's holds, pending ones included. */
  int64_t quota_bytes = 256 * kMiB;
  /** `owner_quota_bytes`, 0–1 PiB: the owner's quota; 0: the node's budget. */
  int64_t owner_quota_bytes = 0;
  /** `max_blob_bytes`, 0–1 PiB: one blob; 0: the account's quota. */
  int64_t max_blob_bytes = 0;
  /** `max_total_bytes`, 16 MiB–1 PiB: all blobs together, each counted once (the node's budget). */
  int64_t max_total_bytes = 2 * kGiB;
  /** `disk_reserve_bytes`, 0–1 TiB: free disk the store never uses. */
  int64_t disk_reserve_bytes = kGiB;
  /** `max_hold_days`, 0–36500: the longest hold; 0: no limit, and only then may a hold have no end. */
  int64_t max_hold_days = 0;
  /** `max_pending`, 1–100: pending holds per account. */
  int64_t max_pending = 4;
  /** `pending_hours`, 1–168: how long a pending blob may go without a chunk landing. */
  int64_t pending_hours = 24;
  /** `read_bytes_per_day`, 0–1 PiB: what one account may read in a day (UTC); 0: no limit. The owner has none. */
  int64_t read_bytes_per_day = 4 * kGiB;
  /** `anyone_by`: who may hold with `read: anyone`: `nobody`, `owner` or `accounts`. */
  AnyoneBy anyone_by = AnyoneBy::kNobody;
  /** `public_read_bytes_per_day`, 0–1 PiB: what strangers may read in a day, all together. */
  int64_t public_read_bytes_per_day = 2 * kGiB;
  /** `public_peer_read_bytes_per_day`, 0–1 PiB: what one stranger (one PeerId) may read in a day. */
  int64_t public_peer_read_bytes_per_day = 256 * kMiB;
  /** `scrub_days`, 1–365: every blob is read back within this cycle. */
  int64_t scrub_days = 30;
  /** `scrub_bytes_per_s`, 64 KiB–1 GiB: how fast the scrubber reads. */
  int64_t scrub_bytes_per_s = 8 * kMiB;

  using Env = relay::SettingsEnv;

  /**
   * Reads `section` (null: none written) and the environment. A value of the wrong type or outside its bounds is an
   * error naming the key, so a typo never quietly keeps the default; keys it does not know go to `unknown`.
   */
  static Roe<StoreSettings> Read(const Object* section, const Env& env, std::vector<std::string>* unknown = nullptr);

  /** What the store enforces, with the relay's grace (`grace_s`). */
  StoreLimits Limits(int64_t grace_s) const;

  /** "on, 256 MiB per account, 2 GiB in all, …" (for the start log). */
  std::string Describe() const;
};

} // namespace pp::node::store
