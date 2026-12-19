#pragma once

#include "core/crypto/blob/BlobId.h"
#include "core/net/RelayStore.h"
#include "node/relay/RelayStanding.h"

#include "common/Error.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

struct sqlite3;

namespace pp::node::store {
using namespace ::pp::core;

/** What the store enforces (projects/store DESIGN § 6; the settings' values). Sizes in bytes, times in seconds. */
struct StoreLimits {
  /** All of one account's holds, pending ones included. */
  uint64_t quota_bytes = uint64_t{256} * 1024 * 1024;
  /** The owner's quota; 0: the node's budget. */
  uint64_t owner_quota_bytes = 0;
  /** One blob; 0: the asker's quota. */
  uint64_t max_blob_bytes = 0;
  /** All blobs together, each counted once: the node's budget. */
  uint64_t max_total_bytes = uint64_t{2} * 1024 * 1024 * 1024;
  /** Free disk the store never uses. */
  uint64_t disk_reserve_bytes = uint64_t{1024} * 1024 * 1024;
  /** The longest hold; 0: no limit, and only then may a hold have no end. */
  int64_t max_hold_s = 0;
  /** Pending holds per account. */
  uint64_t max_pending = 4;
  /** How long a pending blob may go without a chunk landing. */
  int64_t pending_s = 24 * 3600;
  /** What one account may read in a day (UTC); 0: no limit. The owner has none. */
  uint64_t read_bytes_per_day = uint64_t{4} * 1024 * 1024 * 1024;
  /** The grace after an account's standing ends (the relay's `node.relay.grace_days`). */
  int64_t grace_s = 30 * 24 * 3600;
  /** What strangers may read in a day, all together; 0: nothing. */
  uint64_t public_read_bytes_per_day = uint64_t{2} * 1024 * 1024 * 1024;
  /** What one stranger (one PeerId) may read in a day; 0: nothing. */
  uint64_t public_peer_read_bytes_per_day = uint64_t{256} * 1024 * 1024;
};

/** What the relay role says of an account now (node/relay/RelayStanding.h). */
using relay::RelayStanding;

/** An account's standing at the store, grace settled (STORE.md § Standing). */
struct AccountStanding {
  enum class Kind : uint8_t { kActive, kGrace, kGone };
  Kind kind = Kind::kGone;
  /** kGrace: when it ends, Unix ms. */
  int64_t grace_until = 0;
};

/** A blob as the store has it. */
struct BlobRecord {
  BlobId id;
  uint64_t byte_length = 0;
  uint64_t chunk_count = 0;
  /** pending, complete or damaged; withheld apart (`withheld`). */
  StoreState state = StoreState::kPending;
  uint64_t have_count = 0;
  /** A bit per chunk, chunk i in byte i / 8, bit i % 8. */
  std::vector<uint8_t> have;
  bool withheld = false;
  /** A live hold reads `anyone`. */
  bool is_public = false;
  int64_t progress_ms = 0;

  bool Has(uint64_t index) const {
    return index < chunk_count && (have[index / 8] & static_cast<uint8_t>(1u << (index % 8))) != 0;
  }
  uint64_t NeedCount() const { return chunk_count - have_count; }
};

/** `store-hold`, as the store takes it; who may do what is the caller's to say. */
struct HoldAsk {
  std::string account_id;
  BlobId blob_id;
  uint64_t byte_length = 0;
  /** Unix ms; 0: until released. */
  int64_t until = 0;
  StoreRead read = StoreRead::kAccounts;
  /** The relay's owner: the owner's quota. */
  bool owner = false;
  /** Active; false in grace (shorten or keep only). */
  bool may_add = true;
  /** `node.store.anyone_by` lets this account hold with `anyone`. */
  bool anyone_allowed = false;
};

/** Why a hold was refused (STORE.md § Refusals). */
enum class HoldRefusal : uint8_t {
  kNone,
  /** A length of 0, not the blob's, an `until` not ahead, or an id of a scheme this node does not know. */
  kInvalidRequest,
  kBlobTooLarge,
  kQuotaExceeded,
  kPendingLimit,
  kReadOnly,
  kNotOffered,
  kBlobWithheld,
  /** `store_unavailable` `full`: past the node's budget, or too little disk above the reserve. */
  kFull,
};

struct HoldResult {
  HoldRefusal refusal = HoldRefusal::kNone;
  /** kNone: the answer. */
  StoreHoldAnswer answer;
};

/** An account's use, for `usage`. */
struct AccountUse {
  uint64_t bytes_held = 0;
  uint64_t holds = 0;
  uint64_t pending = 0;
  uint64_t read_bytes_today = 0;
};

/** Who reads, for the read allowances (DESIGN § 6). */
struct Reader {
  enum class Kind : uint8_t { kOwner, kAccount, kStranger };
  Kind kind = Kind::kStranger;
  /** The account id, or the stranger's PeerId. */
  std::string key;
};

/** What the sweeper's steps ended. */
struct HoldsEnded {
  int64_t holds = 0;
};

/** A stranger's report of a public blob (STORE.md § Read by anyone), for the operator. */
struct StoreReport {
  BlobId blob_id;
  /** Who reported it: the PeerId its call came from. */
  std::string peer_id;
  /** As given, cut to StoreDb::kMaxReportReasonBytes. */
  std::string reason;
  /** Unix ms. */
  int64_t at_ms = 0;
};

/** Every blob together, for the status page and /metrics. */
struct StoreTotals {
  uint64_t blobs = 0;
  uint64_t bytes = 0;
  uint64_t pending = 0;
  uint64_t damaged = 0;
  uint64_t withheld = 0;
  uint64_t holds = 0;
  /** Holds with an end, and holds anyone may read (the rest last until released, and are for accounts only). */
  uint64_t holds_expiring = 0;
  uint64_t holds_public = 0;
  /** Reports waiting for the operator. */
  uint64_t reports = 0;
  /** Chunks the damaged blobs miss, waiting for a holder's put. */
  uint64_t damaged_chunks = 0;
  /** Bytes read today (UTC) by accounts (the owner too) and by strangers. */
  uint64_t read_bytes_accounts = 0;
  uint64_t read_bytes_strangers = 0;
  /** The most any one account holds, in bytes. */
  uint64_t largest_account_bytes = 0;
};

/**
 * The store's state (projects/store ST015): `<profile dir>/store/store.db` (0600, its folder 0700). Blobs (their
 * length, state and which chunks the node has), holds, accounts in grace, reads per day and withheld blobs. The bytes
 * are BlobFiles'. A chunk is recorded only after BlobFiles synced it; a blob row goes before its files. Synchronous
 * FULL: what it answered is on disk. Thread-safe.
 */
class StoreDb {
public:
  static constexpr int kSchemaVersion = 1; // free to change until a release carries the store
  static constexpr const char* kFileName = "store.db";
  /** A `store-hold` answer's `need` lists at most this many ranges. */
  static constexpr size_t kMaxNeedRanges = kStoreMaxNeedRanges;
  /** Reports kept from one peer in a day (UTC), all reports kept, and a reason's length: the bounds on `store-report`. */
  static constexpr int64_t kMaxReportsPerPeerPerDay = 16;
  static constexpr int64_t kMaxReports = 1000;
  static constexpr size_t kMaxReportReasonBytes = 280;

  /** Unix ms. */
  using Clock = std::function<int64_t()>;
  /** Free bytes on the store's disk; none when unknown (then only the budget limits). */
  using DiskFree = std::function<std::optional<uint64_t>()>;

  struct Options {
    StoreLimits limits;
    Clock clock;
    DiskFree disk_free;
  };

  /** Opens (or creates) `<dir>/store.db`, creating `dir`; refuses a newer schema, untouched. */
  static Roe<std::unique_ptr<StoreDb>> Open(const std::string& dir, Options options);
  ~StoreDb();
  StoreDb(const StoreDb&) = delete;
  StoreDb& operator=(const StoreDb&) = delete;

  // Holds.

  /**
   * Makes or changes `ask.account_id`'s hold on the blob. A new blob is recorded pending, its length reserved against
   * the budget and the disk; a blob the node has whole answers complete. Checks, in order: the request; withheld; what
   * is offered (the longest hold, `anyone`); grace (adding only when active); the blob's size; the quota; the pending
   * holds; the budget and the disk.
   */
  Roe<HoldResult> Hold(const HoldAsk& ask);
  /** Ends the hold; true when there was one. */
  Roe<bool> Release(const std::string& account_id, const BlobId& blob_id);
  /** A page of the account's holds after `after` (a blob id; none for the start), by id; `next` set when more. */
  struct HoldsPage {
    std::vector<StoreHoldRow> rows;
    std::optional<BlobId> next;
  };
  Roe<HoldsPage> List(const std::string& account_id, const std::optional<BlobId>& after, size_t limit);
  Roe<AccountUse> UseOf(const std::string& account_id);

  // Blobs and their chunks.

  /** The blob, when the node has a row for it (held by someone). */
  Roe<std::optional<BlobRecord>> Blob(const BlobId& blob_id);
  /** Whether `account_id` holds the blob. */
  Roe<bool> Holds(const std::string& account_id, const BlobId& blob_id);
  /** The chunks still missing, as ranges [from, to), at most `max_ranges`. */
  static std::vector<StoreChunkRange> NeedOf(const BlobRecord& blob, size_t max_ranges);
  struct Landed {
    uint64_t need_count = 0;
    /** This chunk made the blob whole. */
    bool completed = false;
    /** The node had it already: nothing written. */
    bool already = false;
  };
  /** Chunk `index` is on disk (synced): recorded, and the blob complete when it was the last. */
  Roe<Landed> ChunkLanded(const BlobId& blob_id, uint64_t index);
  /** Chunk `index` no longer matches: missing again, the blob damaged (a pending one stays pending). */
  Roe<void> ChunkLost(const BlobId& blob_id, uint64_t index);

  // Reads.

  /**
   * Takes `bytes` from the reader's allowance for today (UTC): none when within it (counted), else when to try again
   * (the next day's start, Unix ms). Accounts: `read_bytes_per_day` (0: none); the owner: none; strangers: their own
   * cap and all strangers' together.
   */
  Roe<std::optional<int64_t>> TakeRead(const Reader& reader, uint64_t bytes);

  // Standing.

  /**
   * The account's standing now, grace settled against what the relay says (STORE.md § Gates): active or admitted ends
   * a grace (active marks the account as having paid, or needing no payment); not active starts one for an account
   * marked so that keeps something (its pending holds end), and else, or past the grace, ends every hold. A spent
   * grace is not given twice.
   */
  Roe<AccountStanding> Settle(const std::string& account_id, RelayStanding relay);
  /** Keeps the key an account signs with (from its registration), so it can still sign in its grace. */
  Roe<void> KeepKey(const std::string& account_id, const std::string& public_key);
  /** The key kept for the account; none when none. */
  Roe<std::optional<std::string>> KeyOf(const std::string& account_id);
  /** Every account with a hold or a grace running. */
  Roe<std::vector<std::string>> Accounts();
  /** Ends every hold of the account and its grace (a purge); how many holds. */
  Roe<int64_t> Purge(const std::string& account_id);

  // Upkeep.

  /** Ends holds past their `until`; and pending blobs without a chunk landing for `pending_s` lose every hold. */
  Roe<HoldsEnded> EndDue();
  /** Deletes the rows of blobs nobody holds, and their reports (a withheld blob's mark stays); their ids, for BlobFiles. */
  Roe<std::vector<BlobId>> TakeUnheld();
  /** Every blob id with a row. */
  Roe<std::vector<BlobId>> BlobIds();
  /** Drops read counts of days before today. */
  Roe<void> DropOldReads();

  // The scrub (DESIGN § 8): where it got to, kept across restarts.

  struct ScrubPlace {
    /** When the cycle began, and ended (0: not yet), Unix ms; 0 and 0: none ran. */
    int64_t cycle_started_ms = 0;
    int64_t cycle_done_ms = 0;
    /** The last blob read through this cycle (the next is after it), and the one being read and its next chunk. */
    std::optional<BlobId> last;
    std::optional<BlobId> blob;
    uint64_t next_chunk = 0;
  };
  Roe<ScrubPlace> ScrubPlaceNow();
  Roe<void> SetScrubPlace(const ScrubPlace& place);
  /** The next complete or damaged blob after `after` (none: from the first), by id; none past the last. */
  Roe<std::optional<BlobId>> NextToScrub(const std::optional<BlobId>& after);

  // Public blobs.

  /**
   * `store-report`: keeps `peer_id`'s report of the blob when anyone may read it (else it reaches nobody), within the
   * bounds: kMaxReportsPerPeerPerDay from one peer, kMaxReports in all. A peer's later report of the same blob replaces
   * its earlier one. True when kept.
   */
  Roe<bool> Report(const BlobId& blob_id, const std::string& peer_id, const std::string& reason);
  /** The reports kept, newest first, at most `limit`. */
  Roe<std::vector<StoreReport>> Reports(size_t limit);
  /** Drops the blob's reports (the operator answered them); withholding it does too. */
  Roe<void> DropReports(const BlobId& blob_id);

  Roe<void> Withhold(const BlobId& blob_id);
  Roe<void> Unwithhold(const BlobId& blob_id);
  /**
   * Ends every hold of the blob: the operator deletes a withheld blob's bytes (its mark stays, so reads still answer
   * `blob_withheld`). Its row and files go at the next sweep (TakeUnheld). How many holds.
   */
  Roe<int64_t> EndHoldsOf(const BlobId& blob_id);
  /** The operator withholds it; stays so after its bytes are gone (STORE.md § Read by anyone). */
  Roe<bool> IsWithheld(const BlobId& blob_id);

  Roe<StoreTotals> Totals();
  /** Past the budget, or the disk at or below the reserve: nothing new fits (`usage.why_not` `full`). */
  Roe<bool> Full();

  const StoreLimits& Limits() const { return limits_; }
  const std::string& Path() const { return path_; }
  int64_t Now() const;

private:
  StoreDb(sqlite3* db, std::string path, Options options);
  Roe<std::optional<BlobRecord>> BlobLocked(const BlobId& blob_id);
  Roe<int64_t> EndHoldsLocked(const std::string& account_id, bool pending_only);

  mutable std::mutex mu_;
  sqlite3* db_ = nullptr;
  std::string path_;
  StoreLimits limits_;
  Clock clock_;
  DiskFree disk_free_;
};

/** The day (UTC) of a Unix ms time, and the start of the next one. */
int64_t StoreDay(int64_t unix_ms);
int64_t StoreNextDayStart(int64_t unix_ms);

} // namespace pp::node::store
