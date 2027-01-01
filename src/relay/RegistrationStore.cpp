#include "node/relay/RegistrationStore.h"

#include "core/net/certificate/ProviderReceipt.h"

#include "node/relay/RelaySqlite.h"

#include <sqlite3.h>

#include <chrono>
#include <filesystem>
#include <utility>
#include <vector>

namespace pp::node::relay {
using namespace ::pp::core;
namespace {

constexpr const char* kSchema = R"sql(
CREATE TABLE IF NOT EXISTS challenges (
  challenge TEXT PRIMARY KEY,
  public_key TEXT NOT NULL,
  kem_public_key TEXT NOT NULL,
  nickname TEXT NOT NULL,
  expires_at_ms INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS registrations (
  account_id TEXT PRIMARY KEY,
  registration_id TEXT NOT NULL,
  public_key TEXT NOT NULL,
  kem_public_key TEXT NOT NULL,
  kem_binding TEXT NOT NULL,
  nickname TEXT NOT NULL,
  account_card TEXT NOT NULL,
  registered_at_ms INTEGER NOT NULL,
  expires_at_ms INTEGER NOT NULL,
  collect_only INTEGER NOT NULL,
  admitted_at_ms INTEGER NOT NULL DEFAULT 0,
  admitted_until_ms INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS revocations (
  invitee TEXT PRIMARY KEY,
  revoked_at_ms INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS receipt_revokes (
  provider TEXT NOT NULL,
  account_id TEXT NOT NULL,
  revoked_at_ms INTEGER NOT NULL,
  record TEXT NOT NULL,
  PRIMARY KEY (provider, account_id)
);
)sql";

/** Schema 1 to 2: what admitted a registration (when, and until when), and the provider receipt revokes held. */
constexpr const char* kSchema1To2 = R"sql(
ALTER TABLE registrations ADD COLUMN admitted_at_ms INTEGER NOT NULL DEFAULT 0;
ALTER TABLE registrations ADD COLUMN admitted_until_ms INTEGER NOT NULL DEFAULT 0;
CREATE TABLE IF NOT EXISTS receipt_revokes (
  provider TEXT NOT NULL,
  account_id TEXT NOT NULL,
  revoked_at_ms INTEGER NOT NULL,
  record TEXT NOT NULL,
  PRIMARY KEY (provider, account_id)
);
)sql";

constexpr const char* kRegistrationColumns =
    "account_id, registration_id, public_key, kem_public_key, kem_binding, nickname, account_card, registered_at_ms, "
    "expires_at_ms, collect_only, admitted_at_ms, admitted_until_ms";

using sqlite::Stmt;

constexpr const char* kWhat = "registration store";

Error DbError(sqlite3* db, const std::string& doing) {
  return sqlite::DbError(db, kWhat, doing);
}

Roe<void> Exec(sqlite3* db, const char* sql) {
  return sqlite::Exec(db, kWhat, sql);
}

Registration ReadRegistration(const Stmt& s) {
  Registration r;
  r.account_id = s.ColText(0);
  r.registration_id = s.ColText(1);
  r.public_key = s.ColText(2);
  r.kem_public_key = s.ColText(3);
  r.kem_binding = s.ColText(4);
  r.nickname = s.ColText(5);
  r.account_card = s.ColText(6);
  r.registered_at_ms = s.ColInt(7);
  r.expires_at_ms = s.ColInt(8);
  r.collect_only = s.ColInt(9) != 0;
  r.admitted_at_ms = s.ColInt(10);
  r.admitted_until_ms = s.ColInt(11);
  return r;
}

} // namespace

RegistrationStore::RegistrationStore(sqlite3* db, std::string path, Clock clock)
    : db_(db), path_(std::move(path)), clock_(std::move(clock)) {}

RegistrationStore::~RegistrationStore() {
  sqlite3_close(db_);
}

int64_t RegistrationStore::Now() const {
  if (clock_) {
    return clock_();
  }
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

Roe<std::unique_ptr<RegistrationStore>> RegistrationStore::Open(const std::string& dir, Clock clock) {
  auto db = sqlite::OpenStore(kWhat, dir, kFileName, kSchemaVersion,
                              [](sqlite3* db, const int from) { return Exec(db, from == 1 ? kSchema1To2 : kSchema); });
  if (!db) {
    return db.error();
  }
  const std::string path = (std::filesystem::path(dir) / kFileName).string();
  std::unique_ptr<RegistrationStore> store(new RegistrationStore(*db, path, std::move(clock)));
  if (auto expired = store->Expire(); !expired) {
    return expired.error();
  }
  return store;
}

Roe<void> RegistrationStore::PutChallenge(const RegistrationChallenge& c) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "INSERT OR REPLACE INTO challenges VALUES (?, ?, ?, ?, ?)");
  if (!s.ok() || s.Text(1, c.challenge)
                         .Text(2, c.public_key)
                         .Text(3, c.kem_public_key)
                         .Text(4, c.nickname)
                         .Int(5, c.expires_at_ms)
                         .Step() != SQLITE_DONE) {
    return DbError(db_, "cannot store a challenge");
  }
  return {};
}

Roe<std::optional<RegistrationChallenge>> RegistrationStore::TakeChallenge(const std::string& challenge) {
  const std::lock_guard<std::mutex> lock(mu_);
  std::optional<RegistrationChallenge> found;
  {
    Stmt s(db_, "SELECT public_key, kem_public_key, nickname, expires_at_ms FROM challenges WHERE challenge = ?");
    if (!s.ok()) {
      return DbError(db_, "cannot read a challenge");
    }
    s.Text(1, challenge);
    if (s.Step() == SQLITE_ROW && s.ColInt(3) > Now()) {
      found = RegistrationChallenge{.challenge = challenge,
                                    .public_key = s.ColText(0),
                                    .kem_public_key = s.ColText(1),
                                    .nickname = s.ColText(2),
                                    .expires_at_ms = s.ColInt(3)};
    }
  }
  Stmt d(db_, "DELETE FROM challenges WHERE challenge = ?");
  if (!d.ok() || d.Text(1, challenge).Step() != SQLITE_DONE) {
    return DbError(db_, "cannot remove a challenge");
  }
  return found;
}

Roe<void> RegistrationStore::PutRegistration(const Registration& r) {
  const std::lock_guard<std::mutex> lock(mu_);
  const std::string sql = std::string("INSERT OR REPLACE INTO registrations (") + kRegistrationColumns +
                          ") VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)";
  Stmt s(db_, sql.c_str());
  if (!s.ok() || s.Text(1, r.account_id)
                         .Text(2, r.registration_id)
                         .Text(3, r.public_key)
                         .Text(4, r.kem_public_key)
                         .Text(5, r.kem_binding)
                         .Text(6, r.nickname)
                         .Text(7, r.account_card)
                         .Int(8, r.registered_at_ms)
                         .Int(9, r.expires_at_ms)
                         .Int(10, r.collect_only ? 1 : 0)
                         .Int(11, r.admitted_at_ms)
                         .Int(12, r.admitted_until_ms)
                         .Step() != SQLITE_DONE) {
    return DbError(db_, "cannot store a registration");
  }
  return {};
}

Roe<std::optional<Registration>> RegistrationStore::GetRegistration(const std::string& account_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  const std::string sql = std::string("SELECT ") + kRegistrationColumns + " FROM registrations WHERE account_id = ?";
  Stmt s(db_, sql.c_str());
  if (!s.ok()) {
    return DbError(db_, "cannot read a registration");
  }
  s.Text(1, account_id);
  if (s.Step() != SQLITE_ROW) {
    return std::optional<Registration>{};
  }
  return std::optional<Registration>{ReadRegistration(s)};
}

Roe<bool> RegistrationStore::DeleteRegistration(const std::string& account_id, const std::string& registration_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "DELETE FROM registrations WHERE account_id = ? AND registration_id = ?");
  if (!s.ok() || s.Text(1, account_id).Text(2, registration_id).Step() != SQLITE_DONE) {
    return DbError(db_, "cannot remove a registration");
  }
  return sqlite3_changes(db_) > 0;
}

Roe<void> RegistrationStore::SetCollectOnly(const std::string& account_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "UPDATE registrations SET collect_only = 1 WHERE account_id = ?");
  if (!s.ok() || s.Text(1, account_id).Step() != SQLITE_DONE) {
    return DbError(db_, "cannot mark a registration collect-only");
  }
  return {};
}

Roe<void> RegistrationStore::ExtendRegistration(const std::string& account_id, const std::string& registration_id,
                                                const int64_t expires_at_ms) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(
      db_,
      "UPDATE registrations SET expires_at_ms = ? WHERE account_id = ? AND registration_id = ? AND expires_at_ms < ?");
  if (!s.ok() || s.Int(1, expires_at_ms).Text(2, account_id).Text(3, registration_id).Int(4, expires_at_ms).Step() !=
                     SQLITE_DONE) {
    return DbError(db_, "cannot extend a registration");
  }
  return {};
}

Roe<void> RegistrationStore::PutRevocation(const std::string& invitee, const int64_t at_ms) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_,
         "INSERT INTO revocations VALUES (?1, ?2) "
         "ON CONFLICT (invitee) DO UPDATE SET revoked_at_ms = MAX(revoked_at_ms, ?2)");
  if (!s.ok() || s.Text(1, invitee).Int(2, at_ms).Step() != SQLITE_DONE) {
    return DbError(db_, "cannot store a revocation");
  }
  return {};
}

Roe<int64_t> RegistrationStore::RevokedAt(const std::string& invitee) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT revoked_at_ms FROM revocations WHERE invitee = ?");
  if (!s.ok()) {
    return DbError(db_, "cannot read a revocation");
  }
  s.Text(1, invitee);
  return s.Step() == SQLITE_ROW ? s.ColInt(0) : int64_t{0};
}

Roe<int64_t> RegistrationStore::CountRegistrations() {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT COUNT(*) FROM registrations WHERE expires_at_ms > ?");
  if (!s.ok() || s.Int(1, Now()).Step() != SQLITE_ROW) {
    return DbError(db_, "cannot count registrations");
  }
  return s.ColInt(0);
}

Roe<std::vector<Registration>> RegistrationStore::ListRegistrations() {
  const std::lock_guard<std::mutex> lock(mu_);
  const std::string sql = std::string("SELECT ") + kRegistrationColumns + " FROM registrations ORDER BY account_id";
  Stmt s(db_, sql.c_str());
  if (!s.ok()) {
    return DbError(db_, "cannot list registrations");
  }
  std::vector<Registration> all;
  int step = SQLITE_ROW;
  while ((step = s.Step()) == SQLITE_ROW) {
    all.push_back(ReadRegistration(s));
  }
  if (step != SQLITE_DONE) {
    return DbError(db_, "cannot list registrations");
  }
  return all;
}

Roe<std::vector<Registration>> RegistrationStore::ListHeldRegistrations(const std::string& after, const size_t limit) {
  const std::lock_guard<std::mutex> lock(mu_);
  const std::string sql = std::string("SELECT ") + kRegistrationColumns +
                          " FROM registrations WHERE expires_at_ms > ? AND account_id > ? ORDER BY account_id LIMIT ?";
  Stmt s(db_, sql.c_str());
  if (!s.ok()) {
    return DbError(db_, "cannot list registrations");
  }
  s.Int(1, Now()).Text(2, after).Int(3, static_cast<int64_t>(limit));
  std::vector<Registration> page;
  int step = SQLITE_ROW;
  while ((step = s.Step()) == SQLITE_ROW) {
    page.push_back(ReadRegistration(s));
  }
  if (step != SQLITE_DONE) {
    return DbError(db_, "cannot list registrations");
  }
  return page;
}

Roe<bool> RegistrationStore::PutReceiptRevoke(const HeldReceiptRevoke& revoke) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_,
         "INSERT INTO receipt_revokes VALUES (?, ?, ?, ?) ON CONFLICT (provider, account_id) DO UPDATE SET "
         "revoked_at_ms = excluded.revoked_at_ms, record = excluded.record "
         "WHERE excluded.revoked_at_ms > receipt_revokes.revoked_at_ms");
  if (!s.ok() || s.Text(1, revoke.provider)
                         .Text(2, revoke.account_id)
                         .Int(3, revoke.revoked_at_ms)
                         .Text(4, revoke.record)
                         .Step() != SQLITE_DONE) {
    return DbError(db_, "cannot store a receipt revoke");
  }
  return sqlite3_changes(db_) > 0;
}

Roe<std::vector<HeldReceiptRevoke>> RegistrationStore::ReceiptRevokes() {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT provider, account_id, revoked_at_ms, record FROM receipt_revokes ORDER BY provider, account_id");
  if (!s.ok()) {
    return DbError(db_, "cannot read the receipt revokes");
  }
  std::vector<HeldReceiptRevoke> held;
  while (s.Step() == SQLITE_ROW) {
    held.push_back(HeldReceiptRevoke{
        .provider = s.ColText(0), .account_id = s.ColText(1), .revoked_at_ms = s.ColInt(2), .record = s.ColText(3)});
  }
  return held;
}

Roe<int64_t> RegistrationStore::Expire() {
  const std::lock_guard<std::mutex> lock(mu_);
  const int64_t now = Now();
  int64_t removed = 0;
  for (const auto& [sql, before] :
       {std::pair{"DELETE FROM challenges WHERE expires_at_ms <= ?", now},
        std::pair{"DELETE FROM registrations WHERE expires_at_ms <= ?", now},
        std::pair{"DELETE FROM receipt_revokes WHERE revoked_at_ms <= ?", now - core::kProviderReceiptMaxLifetimeMs}}) {
    Stmt s(db_, sql);
    if (!s.ok() || s.Int(1, before).Step() != SQLITE_DONE) {
      return DbError(db_, "cannot expire");
    }
    removed += sqlite3_changes(db_);
  }
  return removed;
}

} // namespace pp::node::relay
