#include "node/relay/PaymentStore.h"

#include "relay/RelaySqlite.h"

#include <sqlite3.h>

#include <filesystem>
#include <utility>

namespace pp::node::relay {
using namespace ::pp::core;
namespace {

using sqlite::Stmt;

constexpr const char* kWhat = "payment store";

constexpr const char* kSchema = R"sql(
CREATE TABLE IF NOT EXISTS offers (
  who INTEGER PRIMARY KEY,
  issued_at_ms INTEGER NOT NULL,
  record TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS paid (
  account_id TEXT PRIMARY KEY,
  paid_until_ms INTEGER NOT NULL
);
)sql";

Error DbError(sqlite3* db, const std::string& doing) {
  return sqlite::DbError(db, kWhat, doing);
}

} // namespace

PaymentStore::PaymentStore(sqlite3* db, std::string path) : db_(db), path_(std::move(path)) {}

PaymentStore::~PaymentStore() {
  sqlite3_close(db_);
}

Roe<std::unique_ptr<PaymentStore>> PaymentStore::Open(const std::string& dir) {
  auto db = sqlite::OpenStore(kWhat, dir, kFileName, kSchemaVersion,
                              [](sqlite3* db, int) { return sqlite::Exec(db, kWhat, kSchema); });
  if (!db) {
    return db.error();
  }
  const std::string path = (std::filesystem::path(dir) / kFileName).string();
  return std::unique_ptr<PaymentStore>(new PaymentStore(*db, path));
}

Roe<void> PaymentStore::PutOffer(const HeldOffer& offer) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "INSERT OR REPLACE INTO offers VALUES (?, ?, ?)");
  if (!s.ok() || s.Int(1, offer.who).Int(2, offer.issued_at_ms).Text(3, offer.record).Step() != SQLITE_DONE) {
    return DbError(db_, "cannot store an offer");
  }
  return {};
}

Roe<std::optional<HeldOffer>> PaymentStore::Offer(const int who) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT who, issued_at_ms, record FROM offers WHERE who = ?");
  if (!s.ok()) {
    return DbError(db_, "cannot read an offer");
  }
  const int rc = s.Int(1, who).Step();
  if (rc == SQLITE_DONE) {
    return std::optional<HeldOffer>();
  }
  if (rc != SQLITE_ROW) {
    return DbError(db_, "cannot read an offer");
  }
  return std::optional<HeldOffer>(
      HeldOffer{.who = static_cast<int>(s.ColInt(0)), .issued_at_ms = s.ColInt(1), .record = s.ColText(2)});
}

Roe<std::vector<HeldOffer>> PaymentStore::Offers() {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT who, issued_at_ms, record FROM offers ORDER BY who");
  if (!s.ok()) {
    return DbError(db_, "cannot read the offers");
  }
  std::vector<HeldOffer> offers;
  int rc = SQLITE_ROW;
  while ((rc = s.Step()) == SQLITE_ROW) {
    offers.push_back(
        HeldOffer{.who = static_cast<int>(s.ColInt(0)), .issued_at_ms = s.ColInt(1), .record = s.ColText(2)});
  }
  if (rc != SQLITE_DONE) {
    return DbError(db_, "cannot read the offers");
  }
  return offers;
}

Roe<int64_t> PaymentStore::PaidUntil(const std::string& account_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT paid_until_ms FROM paid WHERE account_id = ?");
  if (!s.ok()) {
    return DbError(db_, "cannot read paid time");
  }
  const int rc = s.Text(1, account_id).Step();
  if (rc == SQLITE_DONE) {
    return int64_t{0};
  }
  if (rc != SQLITE_ROW) {
    return DbError(db_, "cannot read paid time");
  }
  return s.ColInt(0);
}

} // namespace pp::node::relay
