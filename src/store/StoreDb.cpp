#include "node/store/StoreDb.h"

#include "node/relay/RelaySqlite.h"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <utility>

namespace pp::node::store {
using namespace ::pp::core;
namespace {

using relay::sqlite::Stmt;

constexpr const char* kWhat = "store";
constexpr int64_t kDayMs = 24 * 3600 * 1000;

constexpr const char* kSchema = R"sql(
CREATE TABLE IF NOT EXISTS blobs (
  id BLOB PRIMARY KEY,
  byte_length INTEGER NOT NULL,
  chunk_count INTEGER NOT NULL,
  have BLOB NOT NULL,
  have_count INTEGER NOT NULL,
  have_bytes INTEGER NOT NULL,
  state INTEGER NOT NULL,
  created_ms INTEGER NOT NULL,
  progress_ms INTEGER NOT NULL
) WITHOUT ROWID;
CREATE INDEX IF NOT EXISTS blobs_state ON blobs (state, progress_ms);
CREATE TABLE IF NOT EXISTS holds (
  account_id TEXT NOT NULL,
  blob_id BLOB NOT NULL,
  until_ms INTEGER NOT NULL,
  read INTEGER NOT NULL,
  created_ms INTEGER NOT NULL,
  PRIMARY KEY (account_id, blob_id)
) WITHOUT ROWID;
CREATE INDEX IF NOT EXISTS holds_blob ON holds (blob_id);
CREATE INDEX IF NOT EXISTS holds_until ON holds (until_ms);
CREATE TABLE IF NOT EXISTS accounts (
  account_id TEXT PRIMARY KEY,
  confirmed INTEGER NOT NULL DEFAULT 0,
  public_key TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS grace (
  account_id TEXT PRIMARY KEY,
  until_ms INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS reads (
  day INTEGER NOT NULL,
  who TEXT NOT NULL,
  bytes INTEGER NOT NULL,
  PRIMARY KEY (day, who)
) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS withheld (
  blob_id BLOB PRIMARY KEY,
  at_ms INTEGER NOT NULL
) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS reports (
  blob_id BLOB NOT NULL,
  peer_id TEXT NOT NULL,
  reason TEXT NOT NULL,
  at_ms INTEGER NOT NULL,
  PRIMARY KEY (blob_id, peer_id)
) WITHOUT ROWID;
CREATE INDEX IF NOT EXISTS reports_peer ON reports (peer_id, at_ms);
CREATE INDEX IF NOT EXISTS reports_at ON reports (at_ms);
CREATE TABLE IF NOT EXISTS scrub (
  k INTEGER PRIMARY KEY CHECK (k = 0),
  cycle_started_ms INTEGER NOT NULL,
  cycle_done_ms INTEGER NOT NULL,
  last BLOB NOT NULL,
  blob BLOB NOT NULL,
  next_chunk INTEGER NOT NULL
);
)sql";

// The states as stored; withheld is a mark of its own.
constexpr int64_t kPendingState = 0;
constexpr int64_t kCompleteState = 1;
constexpr int64_t kDamagedState = 2;

int64_t StateCode(const StoreState state) {
  switch (state) {
    case StoreState::kComplete:
      return kCompleteState;
    case StoreState::kDamaged:
      return kDamagedState;
    default:
      return kPendingState;
  }
}

StoreState StateOf(const int64_t code) {
  switch (code) {
    case kCompleteState:
      return StoreState::kComplete;
    case kDamagedState:
      return StoreState::kDamaged;
    default:
      return StoreState::kPending;
  }
}

std::string Key(const BlobId& id) {
  return std::string(reinterpret_cast<const char*>(id.raw().data()), id.raw().size());
}

BlobId IdOf(const std::string& raw) {
  return BlobId::FromRaw(std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(raw.data()), raw.size()))
      .value_or(BlobId());
}

std::string Bytes(const std::vector<uint8_t>& v) {
  return std::string(reinterpret_cast<const char*>(v.data()), v.size());
}

std::vector<uint8_t> ToVector(const std::string& s) {
  return std::vector<uint8_t>(s.begin(), s.end());
}

// At most `max` bytes of `text`, not cutting a UTF-8 character.
std::string CutUtf8(const std::string& text, const size_t max) {
  if (text.size() <= max) {
    return text;
  }
  size_t end = max;
  while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
    --end;
  }
  return text.substr(0, end);
}

int64_t I(const uint64_t v) {
  return static_cast<int64_t>(v);
}

uint64_t U(const int64_t v) {
  return v < 0 ? 0 : static_cast<uint64_t>(v);
}

Error Db(sqlite3* db, const std::string& doing) {
  return relay::sqlite::DbError(db, kWhat, doing);
}

/** One integer a query answers (0 when no row). */
Roe<int64_t> One(sqlite3* db, Stmt& s, const std::string& doing) {
  if (!s.ok()) {
    return Db(db, doing);
  }
  const int rc = s.Step();
  if (rc == SQLITE_ROW) {
    return s.ColInt(0);
  }
  if (rc == SQLITE_DONE) {
    return int64_t{0};
  }
  return Db(db, doing);
}

Roe<void> Done(sqlite3* db, Stmt& s, const std::string& doing) {
  if (!s.ok() || s.Step() != SQLITE_DONE) {
    return Db(db, doing);
  }
  return {};
}

std::string ReadKey(const Reader& reader) {
  return (reader.kind == Reader::Kind::kStranger ? "p:" : "a:") + reader.key;
}

constexpr const char* kAllStrangers = "*";

} // namespace

int64_t StoreDay(const int64_t unix_ms) {
  return unix_ms >= 0 ? unix_ms / kDayMs : (unix_ms - kDayMs + 1) / kDayMs;
}

int64_t StoreNextDayStart(const int64_t unix_ms) {
  return (StoreDay(unix_ms) + 1) * kDayMs;
}

StoreDb::StoreDb(sqlite3* db, std::string path, Options options)
    : db_(db),
      path_(std::move(path)),
      limits_(options.limits),
      clock_(std::move(options.clock)),
      disk_free_(std::move(options.disk_free)) {}

StoreDb::~StoreDb() {
  sqlite3_close(db_);
}

int64_t StoreDb::Now() const {
  if (clock_) {
    return clock_();
  }
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

Roe<std::unique_ptr<StoreDb>> StoreDb::Open(const std::string& dir, Options options) {
  auto opened = relay::sqlite::OpenStore(kWhat, dir, kFileName, kSchemaVersion, [](sqlite3* db, int) -> Roe<void> {
    return relay::sqlite::Exec(db, kWhat, kSchema);
  });
  if (!opened) {
    return opened.error();
  }
  std::unique_ptr<StoreDb> store(new StoreDb(*opened, dir + "/" + kFileName, std::move(options)));
  // What the store answered is on disk after a power cut (DESIGN § 8): every commit synced.
  if (auto r = relay::sqlite::Exec(store->db_, kWhat, "PRAGMA synchronous=FULL;"); !r) {
    return r.error();
  }
  return store;
}

Roe<std::optional<BlobRecord>> StoreDb::BlobLocked(const BlobId& blob_id) {
  Stmt s(db_,
         "SELECT byte_length, chunk_count, have, have_count, state, progress_ms, "
         "EXISTS (SELECT 1 FROM withheld WHERE blob_id = blobs.id), "
         "EXISTS (SELECT 1 FROM holds WHERE blob_id = blobs.id AND read = 2 AND (until_ms = 0 OR until_ms > ?2)) "
         "FROM blobs WHERE id = ?1");
  s.Blob(1, Key(blob_id)).Int(2, Now());
  if (!s.ok()) {
    return Db(db_, "reading a blob");
  }
  const int rc = s.Step();
  if (rc == SQLITE_DONE) {
    return std::optional<BlobRecord>();
  }
  if (rc != SQLITE_ROW) {
    return Db(db_, "reading a blob");
  }
  BlobRecord b;
  b.id = blob_id;
  b.byte_length = U(s.ColInt(0));
  b.chunk_count = U(s.ColInt(1));
  b.have = ToVector(s.ColBlob(2));
  b.have.resize((b.chunk_count + 7) / 8, 0);
  b.have_count = U(s.ColInt(3));
  b.state = StateOf(s.ColInt(4));
  b.progress_ms = s.ColInt(5);
  b.withheld = s.ColInt(6) != 0;
  b.is_public = s.ColInt(7) != 0;
  return std::optional<BlobRecord>(std::move(b));
}

Roe<std::optional<BlobRecord>> StoreDb::Blob(const BlobId& blob_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  return BlobLocked(blob_id);
}

std::vector<StoreChunkRange> StoreDb::NeedOf(const BlobRecord& blob, const size_t max_ranges) {
  std::vector<StoreChunkRange> need;
  uint64_t i = 0;
  while (i < blob.chunk_count && need.size() < max_ranges) {
    if (blob.Has(i)) {
      ++i;
      continue;
    }
    const uint64_t from = i;
    while (i < blob.chunk_count && !blob.Has(i)) {
      ++i;
    }
    need.push_back({from, i});
  }
  return need;
}

Roe<HoldResult> StoreDb::Hold(const HoldAsk& ask) {
  const std::lock_guard<std::mutex> lock(mu_);
  const int64_t now = Now();
  HoldResult result;
  auto refuse = [&result](const HoldRefusal refusal) -> Roe<void> {
    result.refusal = refusal;
    return {};
  };
  auto done = relay::sqlite::Transaction(db_, kWhat, [&]() -> Roe<void> {
    if (ask.byte_length == 0 || !ask.blob_id.known() || (ask.until != 0 && ask.until <= now)) {
      return refuse(HoldRefusal::kInvalidRequest);
    }
    auto blob = BlobLocked(ask.blob_id);
    if (!blob) {
      return blob.error();
    }
    if (*blob && (*blob)->byte_length != ask.byte_length) {
      return refuse(HoldRefusal::kInvalidRequest);
    }
    {
      Stmt s(db_, "SELECT 1 FROM withheld WHERE blob_id = ?");
      s.Blob(1, Key(ask.blob_id));
      auto withheld = One(db_, s, "reading withheld blobs");
      if (!withheld) {
        return withheld.error();
      }
      if (*withheld != 0) {
        return refuse(HoldRefusal::kBlobWithheld);
      }
    }
    if (limits_.max_hold_s > 0 && (ask.until == 0 || ask.until - now > limits_.max_hold_s * 1000)) {
      return refuse(HoldRefusal::kNotOffered);
    }
    if (ask.read == StoreRead::kAnyone && !ask.anyone_allowed) {
      return refuse(HoldRefusal::kNotOffered);
    }
    std::optional<std::pair<int64_t, StoreRead>> held;
    {
      Stmt s(db_, "SELECT until_ms, read FROM holds WHERE account_id = ? AND blob_id = ?");
      s.Text(1, ask.account_id).Blob(2, Key(ask.blob_id));
      if (!s.ok()) {
        return Db(db_, "reading a hold");
      }
      if (s.Step() == SQLITE_ROW) {
        held.emplace(s.ColInt(0), s.ColInt(1) == 2 ? StoreRead::kAnyone : StoreRead::kAccounts);
      }
    }
    if (!ask.may_add) {
      const bool later = held && held->first != 0 && (ask.until == 0 || ask.until > held->first);
      const bool wider = held && ask.read == StoreRead::kAnyone && held->second == StoreRead::kAccounts;
      if (!held || later || wider) {
        return refuse(HoldRefusal::kReadOnly);
      }
    }
    const uint64_t quota = ask.owner ? (limits_.owner_quota_bytes ? limits_.owner_quota_bytes : limits_.max_total_bytes)
                                     : limits_.quota_bytes;
    const uint64_t max_blob = limits_.max_blob_bytes ? std::min(limits_.max_blob_bytes, quota) : quota;
    if (ask.byte_length > max_blob) {
      return refuse(HoldRefusal::kBlobTooLarge);
    }
    if (!held) {
      Stmt use(db_,
               "SELECT COALESCE(SUM(b.byte_length), 0) FROM holds h JOIN blobs b ON b.id = h.blob_id "
               "WHERE h.account_id = ?");
      use.Text(1, ask.account_id);
      auto bytes = One(db_, use, "reading an account's use");
      if (!bytes) {
        return bytes.error();
      }
      if (U(*bytes) + ask.byte_length > quota) {
        return refuse(HoldRefusal::kQuotaExceeded);
      }
      if (!*blob || (*blob)->state == StoreState::kPending) {
        Stmt pending(db_,
                     "SELECT COUNT(*) FROM holds h JOIN blobs b ON b.id = h.blob_id "
                     "WHERE h.account_id = ? AND b.state = 0");
        pending.Text(1, ask.account_id);
        auto count = One(db_, pending, "counting pending holds");
        if (!count) {
          return count.error();
        }
        if (U(*count) >= limits_.max_pending) {
          return refuse(HoldRefusal::kPendingLimit);
        }
      }
    }
    if (!*blob) {
      // A reservation (DESIGN § 6): the length against the budget, and the disk above the reserve after every
      // pending blob's missing bytes.
      Stmt totals(db_, "SELECT COALESCE(SUM(byte_length), 0), COALESCE(SUM(byte_length - have_bytes), 0) FROM blobs");
      if (!totals.ok() || totals.Step() != SQLITE_ROW) {
        return Db(db_, "reading the budget");
      }
      const uint64_t total = U(totals.ColInt(0));
      const uint64_t owed = U(totals.ColInt(1));
      if (total + ask.byte_length > limits_.max_total_bytes) {
        return refuse(HoldRefusal::kFull);
      }
      if (disk_free_) {
        if (const auto free = disk_free_(); free && *free < limits_.disk_reserve_bytes + owed + ask.byte_length) {
          return refuse(HoldRefusal::kFull);
        }
      }
      const uint64_t chunks = BlobChunkCount(ask.byte_length);
      Stmt add(db_,
               "INSERT INTO blobs (id, byte_length, chunk_count, have, have_count, have_bytes, state, created_ms, "
               "progress_ms) VALUES (?, ?, ?, ?, 0, 0, 0, ?, ?)");
      add.Blob(1, Key(ask.blob_id))
          .Int(2, I(ask.byte_length))
          .Int(3, I(chunks))
          .Blob(4, std::string((chunks + 7) / 8, '\0'))
          .Int(5, now)
          .Int(6, now);
      if (auto r = Done(db_, add, "adding a blob"); !r) {
        return r;
      }
    }
    Stmt put(db_,
             "INSERT INTO holds (account_id, blob_id, until_ms, read, created_ms) VALUES (?1, ?2, ?3, ?4, ?5) "
             "ON CONFLICT (account_id, blob_id) DO UPDATE SET until_ms = ?3, read = ?4");
    put.Text(1, ask.account_id)
        .Blob(2, Key(ask.blob_id))
        .Int(3, ask.until)
        .Int(4, static_cast<int64_t>(ask.read))
        .Int(5, now);
    if (auto r = Done(db_, put, "keeping a hold"); !r) {
      return r;
    }
    auto now_blob = BlobLocked(ask.blob_id);
    if (!now_blob || !*now_blob) {
      return now_blob ? Roe<void>(Db(db_, "reading the held blob")) : Roe<void>(now_blob.error());
    }
    const BlobRecord& b = **now_blob;
    result.answer.state = b.state;
    result.answer.until = ask.until;
    result.answer.read = ask.read;
    result.answer.chunk_count = b.chunk_count;
    if (b.state != StoreState::kComplete) {
      result.answer.need = NeedOf(b, kMaxNeedRanges);
    }
    return {};
  });
  if (!done) {
    return done.error();
  }
  return result;
}

Roe<bool> StoreDb::Release(const std::string& account_id, const BlobId& blob_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "DELETE FROM holds WHERE account_id = ? AND blob_id = ?");
  s.Text(1, account_id).Blob(2, Key(blob_id));
  if (auto r = Done(db_, s, "releasing a hold"); !r) {
    return r.error();
  }
  return sqlite3_changes(db_) > 0;
}

Roe<bool> StoreDb::Holds(const std::string& account_id, const BlobId& blob_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT 1 FROM holds WHERE account_id = ? AND blob_id = ?");
  s.Text(1, account_id).Blob(2, Key(blob_id));
  auto found = One(db_, s, "reading a hold");
  if (!found) {
    return found.error();
  }
  return *found != 0;
}

Roe<StoreDb::HoldsPage> StoreDb::List(const std::string& account_id, const std::optional<BlobId>& after,
                                      const size_t limit) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_,
         "SELECT h.blob_id, b.byte_length, h.until_ms, h.read, b.state, b.chunk_count - b.have_count, "
         "EXISTS (SELECT 1 FROM withheld w WHERE w.blob_id = h.blob_id) "
         "FROM holds h JOIN blobs b ON b.id = h.blob_id WHERE h.account_id = ?1 AND h.blob_id > ?2 "
         "ORDER BY h.blob_id LIMIT ?3");
  s.Text(1, account_id).Blob(2, after ? Key(*after) : std::string()).Int(3, static_cast<int64_t>(limit) + 1);
  if (!s.ok()) {
    return Db(db_, "listing holds");
  }
  HoldsPage page;
  int rc = 0;
  while ((rc = s.Step()) == SQLITE_ROW) {
    if (page.rows.size() == limit) {
      page.next = page.rows.back().blob_id;
      break;
    }
    StoreHoldRow row;
    row.blob_id = IdOf(s.ColBlob(0));
    row.byte_length = U(s.ColInt(1));
    row.until = s.ColInt(2);
    row.read = s.ColInt(3) == 2 ? StoreRead::kAnyone : StoreRead::kAccounts;
    row.state = s.ColInt(6) != 0 ? StoreState::kWithheld : StateOf(s.ColInt(4));
    if (row.state == StoreState::kPending || row.state == StoreState::kDamaged) {
      row.need_count = U(s.ColInt(5));
    }
    page.rows.push_back(std::move(row));
  }
  if (rc != SQLITE_ROW && rc != SQLITE_DONE) {
    return Db(db_, "listing holds");
  }
  return page;
}

Roe<AccountUse> StoreDb::UseOf(const std::string& account_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  AccountUse use;
  Stmt s(db_,
         "SELECT COALESCE(SUM(b.byte_length), 0), COUNT(*), COALESCE(SUM(b.state = 0), 0) FROM holds h "
         "JOIN blobs b ON b.id = h.blob_id WHERE h.account_id = ?");
  s.Text(1, account_id);
  if (!s.ok() || s.Step() != SQLITE_ROW) {
    return Db(db_, "reading an account's use");
  }
  use.bytes_held = U(s.ColInt(0));
  use.holds = U(s.ColInt(1));
  use.pending = U(s.ColInt(2));
  Stmt r(db_, "SELECT bytes FROM reads WHERE day = ? AND who = ?");
  r.Int(1, StoreDay(Now())).Text(2, "a:" + account_id);
  auto read = One(db_, r, "reading an account's reads");
  if (!read) {
    return read.error();
  }
  use.read_bytes_today = U(*read);
  return use;
}

Roe<StoreDb::Landed> StoreDb::ChunkLanded(const BlobId& blob_id, const uint64_t index) {
  const std::lock_guard<std::mutex> lock(mu_);
  Landed landed;
  auto done = relay::sqlite::Transaction(db_, kWhat, [&]() -> Roe<void> {
    auto blob = BlobLocked(blob_id);
    if (!blob) {
      return blob.error();
    }
    if (!*blob || index >= (*blob)->chunk_count) {
      return Error("store: no chunk " + std::to_string(index) + " of " + blob_id.ToString());
    }
    BlobRecord& b = **blob;
    if (b.Has(index)) {
      landed.already = true;
      landed.need_count = b.NeedCount();
      return {};
    }
    b.have[index / 8] = static_cast<uint8_t>(b.have[index / 8] | (1u << (index % 8)));
    ++b.have_count;
    const bool whole = b.have_count == b.chunk_count;
    landed.completed = whole;
    landed.need_count = b.NeedCount();
    Stmt s(db_,
           "UPDATE blobs SET have = ?, have_count = ?, have_bytes = have_bytes + ?, progress_ms = ?, "
           "state = ? WHERE id = ?");
    s.Blob(1, Bytes(b.have))
        .Int(2, I(b.have_count))
        .Int(3, I(BlobChunkSize(b.byte_length, index)))
        .Int(4, Now())
        .Int(5, whole ? kCompleteState : StateCode(b.state))
        .Blob(6, Key(blob_id));
    return Done(db_, s, "recording a chunk");
  });
  if (!done) {
    return done.error();
  }
  return landed;
}

Roe<void> StoreDb::ChunkLost(const BlobId& blob_id, const uint64_t index) {
  const std::lock_guard<std::mutex> lock(mu_);
  return relay::sqlite::Transaction(db_, kWhat, [&]() -> Roe<void> {
    auto blob = BlobLocked(blob_id);
    if (!blob) {
      return blob.error();
    }
    if (!*blob || !(*blob)->Has(index)) {
      return {};
    }
    BlobRecord& b = **blob;
    b.have[index / 8] = static_cast<uint8_t>(b.have[index / 8] & ~(1u << (index % 8)));
    --b.have_count;
    Stmt s(db_, "UPDATE blobs SET have = ?, have_count = ?, have_bytes = have_bytes - ?, state = ? WHERE id = ?");
    s.Blob(1, Bytes(b.have))
        .Int(2, I(b.have_count))
        .Int(3, I(BlobChunkSize(b.byte_length, index)))
        .Int(4, b.state == StoreState::kPending ? kPendingState : kDamagedState)
        .Blob(5, Key(blob_id));
    return Done(db_, s, "recording a lost chunk");
  });
}

Roe<std::optional<int64_t>> StoreDb::TakeRead(const Reader& reader, const uint64_t bytes) {
  const std::lock_guard<std::mutex> lock(mu_);
  const int64_t now = Now();
  const int64_t day = StoreDay(now);
  std::optional<int64_t> refused;
  auto read_of = [&](const std::string& who) -> Roe<uint64_t> {
    Stmt s(db_, "SELECT bytes FROM reads WHERE day = ? AND who = ?");
    s.Int(1, day).Text(2, who);
    auto v = One(db_, s, "reading reads");
    if (!v) {
      return v.error();
    }
    return U(*v);
  };
  auto add = [&](const std::string& who) -> Roe<void> {
    Stmt s(db_,
           "INSERT INTO reads (day, who, bytes) VALUES (?1, ?2, ?3) "
           "ON CONFLICT (day, who) DO UPDATE SET bytes = bytes + ?3");
    s.Int(1, day).Text(2, who).Int(3, I(bytes));
    return Done(db_, s, "counting a read");
  };
  auto done = relay::sqlite::Transaction(db_, kWhat, [&]() -> Roe<void> {
    const std::string who = ReadKey(reader);
    if (reader.kind == Reader::Kind::kOwner) {
      return add(who);
    }
    if (reader.kind == Reader::Kind::kAccount) {
      if (limits_.read_bytes_per_day > 0) {
        auto today = read_of(who);
        if (!today) {
          return today.error();
        }
        if (*today + bytes > limits_.read_bytes_per_day) {
          refused = StoreNextDayStart(now);
          return {};
        }
      }
      return add(who);
    }
    auto mine = read_of(who);
    auto all = read_of(kAllStrangers);
    if (!mine || !all) {
      return !mine ? mine.error() : all.error();
    }
    if (*mine + bytes > limits_.public_peer_read_bytes_per_day || *all + bytes > limits_.public_read_bytes_per_day) {
      refused = StoreNextDayStart(now);
      return {};
    }
    if (auto r = add(who); !r) {
      return r;
    }
    return add(kAllStrangers);
  });
  if (!done) {
    return done.error();
  }
  return refused;
}

Roe<int64_t> StoreDb::EndHoldsLocked(const std::string& account_id, const bool pending_only) {
  Stmt s(db_, pending_only ? "DELETE FROM holds WHERE account_id = ? AND blob_id IN (SELECT id FROM blobs WHERE "
                             "state = 0)"
                           : "DELETE FROM holds WHERE account_id = ?");
  s.Text(1, account_id);
  if (auto r = Done(db_, s, "ending an account's holds"); !r) {
    return r.error();
  }
  return static_cast<int64_t>(sqlite3_changes(db_));
}

Roe<AccountStanding> StoreDb::Settle(const std::string& account_id, const RelayStanding relay) {
  const std::lock_guard<std::mutex> lock(mu_);
  const int64_t now = Now();
  AccountStanding standing;
  auto done = relay::sqlite::Transaction(db_, kWhat, [&]() -> Roe<void> {
    std::optional<int64_t> grace_until;
    {
      Stmt s(db_, "SELECT until_ms FROM grace WHERE account_id = ?");
      s.Text(1, account_id);
      if (!s.ok()) {
        return Db(db_, "reading a grace");
      }
      if (s.Step() == SQLITE_ROW) {
        grace_until = s.ColInt(0);
      }
    }
    if (relay != RelayStanding::kNotActive) {
      standing.kind = AccountStanding::Kind::kActive;
      if (relay == RelayStanding::kActive) {
        Stmt s(db_,
               "INSERT INTO accounts (account_id, confirmed) VALUES (?, 1) "
               "ON CONFLICT (account_id) DO UPDATE SET confirmed = 1");
        s.Text(1, account_id);
        if (auto r = Done(db_, s, "marking an account"); !r) {
          return r;
        }
      }
      if (grace_until) {
        Stmt s(db_, "DELETE FROM grace WHERE account_id = ?");
        s.Text(1, account_id);
        return Done(db_, s, "ending a grace");
      }
      return {};
    }
    // Gone: every hold ends. A spent grace keeps its row (its end in the past) until the account is active again, so
    // a second stop gives no second grace.
    auto gone = [&](const bool mark_spent) -> Roe<void> {
      standing.kind = AccountStanding::Kind::kGone;
      if (auto ended = EndHoldsLocked(account_id, false); !ended) {
        return ended.error();
      }
      if (!mark_spent) {
        return {};
      }
      Stmt s(db_,
             "INSERT INTO grace (account_id, until_ms) VALUES (?1, ?2) "
             "ON CONFLICT (account_id) DO UPDATE SET until_ms = MIN(until_ms, ?2)");
      s.Text(1, account_id).Int(2, now);
      return Done(db_, s, "spending a grace");
    };
    if (grace_until) {
      if (now < *grace_until) {
        standing.kind = AccountStanding::Kind::kGrace;
        standing.grace_until = *grace_until;
        return {};
      }
      return gone(true);
    }
    Stmt confirmed(db_, "SELECT confirmed FROM accounts WHERE account_id = ?");
    confirmed.Text(1, account_id);
    auto paid = One(db_, confirmed, "reading an account");
    if (!paid) {
      return paid.error();
    }
    if (*paid == 0) {
      // Never active but on an admission whose payment never became final: it paid nothing, so no grace.
      return gone(false);
    }
    Stmt holds(db_, "SELECT COUNT(*) FROM holds WHERE account_id = ?");
    holds.Text(1, account_id);
    auto count = One(db_, holds, "counting an account's holds");
    if (!count) {
      return count.error();
    }
    if (*count == 0) {
      // Nothing kept here: nothing to give time to move.
      standing.kind = AccountStanding::Kind::kGone;
      return {};
    }
    standing.kind = AccountStanding::Kind::kGrace;
    standing.grace_until = now + limits_.grace_s * 1000;
    Stmt s(db_, "INSERT INTO grace (account_id, until_ms) VALUES (?, ?)");
    s.Text(1, account_id).Int(2, standing.grace_until);
    if (auto r = Done(db_, s, "starting a grace"); !r) {
      return r;
    }
    if (auto ended = EndHoldsLocked(account_id, true); !ended) {
      return ended.error();
    }
    return {};
  });
  if (!done) {
    return done.error();
  }
  return standing;
}

Roe<void> StoreDb::KeepKey(const std::string& account_id, const std::string& public_key) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_,
         "INSERT INTO accounts (account_id, public_key) VALUES (?1, ?2) "
         "ON CONFLICT (account_id) DO UPDATE SET public_key = ?2 WHERE public_key != ?2");
  s.Text(1, account_id).Text(2, public_key);
  return Done(db_, s, "keeping an account's key");
}

Roe<std::optional<std::string>> StoreDb::KeyOf(const std::string& account_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT public_key FROM accounts WHERE account_id = ? AND public_key != ''");
  s.Text(1, account_id);
  if (!s.ok()) {
    return Db(db_, "reading an account's key");
  }
  const int rc = s.Step();
  if (rc == SQLITE_ROW) {
    return std::optional<std::string>(s.ColText(0));
  }
  if (rc != SQLITE_DONE) {
    return Db(db_, "reading an account's key");
  }
  return std::optional<std::string>();
}

Roe<std::vector<std::string>> StoreDb::Accounts() {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT account_id FROM holds UNION SELECT account_id FROM grace WHERE until_ms > ?");
  s.Int(1, Now());
  if (!s.ok()) {
    return Db(db_, "listing accounts");
  }
  std::vector<std::string> accounts;
  int rc = 0;
  while ((rc = s.Step()) == SQLITE_ROW) {
    accounts.push_back(s.ColText(0));
  }
  if (rc != SQLITE_DONE) {
    return Db(db_, "listing accounts");
  }
  return accounts;
}

Roe<int64_t> StoreDb::Purge(const std::string& account_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  int64_t ended = 0;
  auto done = relay::sqlite::Transaction(db_, kWhat, [&]() -> Roe<void> {
    auto n = EndHoldsLocked(account_id, false);
    if (!n) {
      return n.error();
    }
    ended = *n;
    Stmt s(db_,
           "INSERT INTO grace (account_id, until_ms) VALUES (?1, ?2) "
           "ON CONFLICT (account_id) DO UPDATE SET until_ms = MIN(until_ms, ?2)");
    s.Text(1, account_id).Int(2, Now());
    return Done(db_, s, "purging an account");
  });
  if (!done) {
    return done.error();
  }
  return ended;
}

Roe<HoldsEnded> StoreDb::EndDue() {
  const std::lock_guard<std::mutex> lock(mu_);
  const int64_t now = Now();
  HoldsEnded ended;
  auto done = relay::sqlite::Transaction(db_, kWhat, [&]() -> Roe<void> {
    Stmt due(db_, "DELETE FROM holds WHERE until_ms > 0 AND until_ms <= ?");
    due.Int(1, now);
    if (auto r = Done(db_, due, "ending holds past their time"); !r) {
      return r;
    }
    ended.holds += sqlite3_changes(db_);
    Stmt stalled(db_, "DELETE FROM holds WHERE blob_id IN (SELECT id FROM blobs WHERE state = 0 AND progress_ms <= ?)");
    stalled.Int(1, now - limits_.pending_s * 1000);
    if (auto r = Done(db_, stalled, "ending stalled pending holds"); !r) {
      return r;
    }
    ended.holds += sqlite3_changes(db_);
    return {};
  });
  if (!done) {
    return done.error();
  }
  return ended;
}

Roe<std::vector<BlobId>> StoreDb::TakeUnheld() {
  const std::lock_guard<std::mutex> lock(mu_);
  std::vector<BlobId> gone;
  auto done = relay::sqlite::Transaction(db_, kWhat, [&]() -> Roe<void> {
    Stmt s(db_, "DELETE FROM blobs WHERE NOT EXISTS (SELECT 1 FROM holds WHERE blob_id = blobs.id) RETURNING id");
    if (!s.ok()) {
      return Db(db_, "deleting unheld blobs");
    }
    int rc = 0;
    while ((rc = s.Step()) == SQLITE_ROW) {
      gone.push_back(IdOf(s.ColBlob(0)));
    }
    if (rc != SQLITE_DONE) {
      return Db(db_, "deleting unheld blobs");
    }
    Stmt reports(db_, "DELETE FROM reports WHERE NOT EXISTS (SELECT 1 FROM blobs WHERE id = reports.blob_id)");
    return Done(db_, reports, "dropping the reports of unheld blobs");
  });
  if (!done) {
    return done.error();
  }
  return gone;
}

Roe<std::vector<BlobId>> StoreDb::BlobIds() {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT id FROM blobs ORDER BY id");
  if (!s.ok()) {
    return Db(db_, "listing blobs");
  }
  std::vector<BlobId> ids;
  int rc = 0;
  while ((rc = s.Step()) == SQLITE_ROW) {
    ids.push_back(IdOf(s.ColBlob(0)));
  }
  if (rc != SQLITE_DONE) {
    return Db(db_, "listing blobs");
  }
  return ids;
}

Roe<StoreDb::ScrubPlace> StoreDb::ScrubPlaceNow() {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT cycle_started_ms, cycle_done_ms, last, blob, next_chunk FROM scrub WHERE k = 0");
  if (!s.ok()) {
    return Db(db_, "reading the scrub's place");
  }
  ScrubPlace place;
  const int rc = s.Step();
  if (rc == SQLITE_ROW) {
    place.cycle_started_ms = s.ColInt(0);
    place.cycle_done_ms = s.ColInt(1);
    if (const std::string last = s.ColBlob(2); !last.empty()) {
      place.last = IdOf(last);
    }
    if (const std::string blob = s.ColBlob(3); !blob.empty()) {
      place.blob = IdOf(blob);
    }
    place.next_chunk = U(s.ColInt(4));
  } else if (rc != SQLITE_DONE) {
    return Db(db_, "reading the scrub's place");
  }
  return place;
}

Roe<void> StoreDb::SetScrubPlace(const ScrubPlace& place) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_,
         "INSERT INTO scrub (k, cycle_started_ms, cycle_done_ms, last, blob, next_chunk) VALUES (0, ?, ?, ?, ?, ?) "
         "ON CONFLICT (k) DO UPDATE SET cycle_started_ms = excluded.cycle_started_ms, "
         "cycle_done_ms = excluded.cycle_done_ms, last = excluded.last, blob = excluded.blob, "
         "next_chunk = excluded.next_chunk");
  s.Int(1, place.cycle_started_ms)
      .Int(2, place.cycle_done_ms)
      .Blob(3, place.last ? Key(*place.last) : std::string())
      .Blob(4, place.blob ? Key(*place.blob) : std::string())
      .Int(5, static_cast<int64_t>(place.next_chunk));
  return Done(db_, s, "keeping the scrub's place");
}

Roe<std::optional<BlobId>> StoreDb::NextToScrub(const std::optional<BlobId>& after) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT id FROM blobs WHERE state IN (1, 2) AND id > ? ORDER BY id LIMIT 1");
  s.Blob(1, after ? Key(*after) : std::string());
  if (!s.ok()) {
    return Db(db_, "finding the next blob to scrub");
  }
  const int rc = s.Step();
  if (rc == SQLITE_ROW) {
    return std::optional<BlobId>(IdOf(s.ColBlob(0)));
  }
  if (rc != SQLITE_DONE) {
    return Db(db_, "finding the next blob to scrub");
  }
  return std::optional<BlobId>();
}

Roe<void> StoreDb::DropOldReads() {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "DELETE FROM reads WHERE day < ?");
  s.Int(1, StoreDay(Now()));
  return Done(db_, s, "dropping old reads");
}

Roe<bool> StoreDb::Report(const BlobId& blob_id, const std::string& peer_id, const std::string& reason) {
  const std::lock_guard<std::mutex> lock(mu_);
  const int64_t now = Now();
  bool kept = false;
  auto done = relay::sqlite::Transaction(db_, kWhat, [&]() -> Roe<void> {
    auto blob = BlobLocked(blob_id);
    if (!blob) {
      return blob.error();
    }
    if (!*blob || !(*blob)->is_public || (*blob)->withheld) {
      return {}; // reaches nobody: not public, or already withheld
    }
    Stmt mine(db_, "SELECT COUNT(*) FROM reports WHERE peer_id = ? AND at_ms >= ? AND blob_id != ?");
    mine.Text(1, peer_id).Int(2, StoreDay(now) * kDayMs).Blob(3, Key(blob_id));
    auto today = One(db_, mine, "counting a peer's reports");
    if (!today) {
      return today.error();
    }
    if (*today >= kMaxReportsPerPeerPerDay) {
      return {};
    }
    Stmt all(db_, "SELECT COUNT(*), EXISTS (SELECT 1 FROM reports WHERE blob_id = ? AND peer_id = ?) FROM reports");
    all.Blob(1, Key(blob_id)).Text(2, peer_id);
    if (!all.ok() || all.Step() != SQLITE_ROW) {
      return Db(db_, "counting reports");
    }
    if (all.ColInt(0) >= kMaxReports && all.ColInt(1) == 0) {
      return {};
    }
    Stmt put(db_,
             "INSERT INTO reports (blob_id, peer_id, reason, at_ms) VALUES (?1, ?2, ?3, ?4) "
             "ON CONFLICT (blob_id, peer_id) DO UPDATE SET reason = ?3, at_ms = ?4");
    put.Blob(1, Key(blob_id)).Text(2, peer_id).Text(3, CutUtf8(reason, kMaxReportReasonBytes)).Int(4, now);
    if (auto r = Done(db_, put, "keeping a report"); !r) {
      return r;
    }
    kept = true;
    return {};
  });
  if (!done) {
    return done.error();
  }
  return kept;
}

Roe<std::vector<StoreReport>> StoreDb::Reports(const size_t limit) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT blob_id, peer_id, reason, at_ms FROM reports ORDER BY at_ms DESC, blob_id LIMIT ?");
  s.Int(1, I(limit));
  if (!s.ok()) {
    return Db(db_, "reading reports");
  }
  std::vector<StoreReport> reports;
  int rc = 0;
  while ((rc = s.Step()) == SQLITE_ROW) {
    reports.push_back(StoreReport{
        .blob_id = IdOf(s.ColBlob(0)), .peer_id = s.ColText(1), .reason = s.ColText(2), .at_ms = s.ColInt(3)});
  }
  if (rc != SQLITE_DONE) {
    return Db(db_, "reading reports");
  }
  return reports;
}

Roe<void> StoreDb::DropReports(const BlobId& blob_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "DELETE FROM reports WHERE blob_id = ?");
  s.Blob(1, Key(blob_id));
  return Done(db_, s, "dropping a blob's reports");
}

Roe<void> StoreDb::Withhold(const BlobId& blob_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  return relay::sqlite::Transaction(db_, kWhat, [&]() -> Roe<void> {
    Stmt s(db_, "INSERT INTO withheld (blob_id, at_ms) VALUES (?, ?) ON CONFLICT (blob_id) DO NOTHING");
    s.Blob(1, Key(blob_id)).Int(2, Now());
    if (auto r = Done(db_, s, "withholding a blob"); !r) {
      return r;
    }
    Stmt reports(db_, "DELETE FROM reports WHERE blob_id = ?");
    reports.Blob(1, Key(blob_id));
    return Done(db_, reports, "dropping a withheld blob's reports");
  });
}

Roe<bool> StoreDb::IsWithheld(const BlobId& blob_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT EXISTS (SELECT 1 FROM withheld WHERE blob_id = ?)");
  s.Blob(1, Key(blob_id));
  auto withheld = One(db_, s, "reading withheld blobs");
  if (!withheld) {
    return withheld.error();
  }
  return *withheld != 0;
}

Roe<int64_t> StoreDb::EndHoldsOf(const BlobId& blob_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "DELETE FROM holds WHERE blob_id = ?");
  s.Blob(1, Key(blob_id));
  if (auto r = Done(db_, s, "ending a blob's holds"); !r) {
    return r.error();
  }
  return static_cast<int64_t>(sqlite3_changes(db_));
}

Roe<void> StoreDb::Unwithhold(const BlobId& blob_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "DELETE FROM withheld WHERE blob_id = ?");
  s.Blob(1, Key(blob_id));
  return Done(db_, s, "releasing a withheld blob");
}

Roe<StoreTotals> StoreDb::Totals() {
  const std::lock_guard<std::mutex> lock(mu_);
  StoreTotals totals;
  Stmt s(db_,
         "SELECT COUNT(*), COALESCE(SUM(byte_length), 0), COALESCE(SUM(state = 0), 0), "
         "COALESCE(SUM(state = 2), 0), (SELECT COUNT(*) FROM withheld), (SELECT COUNT(*) FROM holds), "
         "(SELECT COUNT(*) FROM reports), "
         "(SELECT COALESCE(MAX(t), 0) FROM (SELECT SUM(b.byte_length) AS t FROM holds h JOIN blobs b "
         "ON b.id = h.blob_id GROUP BY h.account_id)) FROM blobs");
  if (!s.ok() || s.Step() != SQLITE_ROW) {
    return Db(db_, "reading the totals");
  }
  totals.blobs = U(s.ColInt(0));
  totals.bytes = U(s.ColInt(1));
  totals.pending = U(s.ColInt(2));
  totals.damaged = U(s.ColInt(3));
  totals.withheld = U(s.ColInt(4));
  totals.holds = U(s.ColInt(5));
  totals.reports = U(s.ColInt(6));
  totals.largest_account_bytes = U(s.ColInt(7));
  const int64_t now = Now();
  Stmt more(db_,
            "SELECT (SELECT COUNT(*) FROM holds WHERE until_ms != 0), (SELECT COUNT(*) FROM holds WHERE read = 2), "
            "(SELECT COALESCE(SUM(chunk_count - have_count), 0) FROM blobs WHERE state = 2), "
            "(SELECT COALESCE(SUM(bytes), 0) FROM reads WHERE day = ?1 AND who LIKE 'a:%'), "
            "(SELECT COALESCE(SUM(bytes), 0) FROM reads WHERE day = ?1 AND who = ?2)");
  more.Int(1, StoreDay(now)).Text(2, kAllStrangers);
  if (!more.ok() || more.Step() != SQLITE_ROW) {
    return Db(db_, "reading the totals");
  }
  totals.holds_expiring = U(more.ColInt(0));
  totals.holds_public = U(more.ColInt(1));
  totals.damaged_chunks = U(more.ColInt(2));
  totals.read_bytes_accounts = U(more.ColInt(3));
  totals.read_bytes_strangers = U(more.ColInt(4));
  return totals;
}

Roe<bool> StoreDb::Full() {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT COALESCE(SUM(byte_length), 0) FROM blobs");
  auto total = One(db_, s, "reading the budget");
  if (!total) {
    return total.error();
  }
  if (U(*total) >= limits_.max_total_bytes) {
    return true;
  }
  if (disk_free_) {
    if (const auto free = disk_free_(); free && *free <= limits_.disk_reserve_bytes) {
      return true;
    }
  }
  return false;
}

} // namespace pp::node::store
