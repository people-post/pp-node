#include "node/relay/PaymentStore.h"

#include "node/relay/RelaySqlite.h"

#include <sqlite3.h>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <limits>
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
CREATE TABLE IF NOT EXISTS end_notice (
  k INTEGER PRIMARY KEY CHECK (k = 0),
  issued_at_ms INTEGER NOT NULL,
  record TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS paid (
  account_id TEXT PRIMARY KEY,
  paid_until_ms INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS quotes (
  reference TEXT PRIMARY KEY,
  account_id TEXT NOT NULL,
  network TEXT NOT NULL,
  pay_to TEXT NOT NULL,
  amount TEXT NOT NULL,
  periods INTEGER NOT NULL,
  offer_issued_at_ms INTEGER NOT NULL,
  created_ms INTEGER NOT NULL,
  expires_at_ms INTEGER NOT NULL,
  received TEXT NOT NULL,
  credited_ms INTEGER
);
CREATE INDEX IF NOT EXISTS quotes_account ON quotes (account_id, created_ms);
CREATE INDEX IF NOT EXISTS quotes_target ON quotes (network, pay_to);
CREATE TABLE IF NOT EXISTS counted (
  network TEXT NOT NULL,
  genesis BLOB NOT NULL,
  height INTEGER NOT NULL,
  idx INTEGER NOT NULL,
  reference TEXT NOT NULL,
  amount TEXT NOT NULL,
  PRIMARY KEY (network, genesis, height, idx)
);
CREATE INDEX IF NOT EXISTS counted_reference ON counted (reference);
CREATE TABLE IF NOT EXISTS cursors (
  network TEXT NOT NULL,
  pay_to TEXT NOT NULL,
  next_height INTEGER NOT NULL,
  last_hash BLOB NOT NULL,
  PRIMARY KEY (network, pay_to)
);
)sql";

// 64-bit amounts and accounts are kept as decimal text: SQLite's integers are signed.
std::string Dec(const uint64_t v) {
  return std::to_string(v);
}

uint64_t ReadDec(const std::string& text) {
  uint64_t v = 0;
  std::from_chars(text.data(), text.data() + text.size(), v);
  return v;
}

constexpr const char* kQuoteColumns =
    "reference, account_id, network, pay_to, amount, periods, offer_issued_at_ms, "
    "created_ms, expires_at_ms, received, credited_ms";

PaymentQuote ReadQuote(const Stmt& s) {
  PaymentQuote q;
  q.reference = s.ColText(0);
  q.account_id = s.ColText(1);
  q.network = s.ColText(2);
  q.pay_to = ReadDec(s.ColText(3));
  q.amount = ReadDec(s.ColText(4));
  q.periods = static_cast<uint32_t>(s.ColInt(5));
  q.offer_issued_at_ms = s.ColInt(6);
  q.created_ms = s.ColInt(7);
  q.expires_at_ms = s.ColInt(8);
  q.received = ReadDec(s.ColText(9));
  if (!s.ColNull(10)) {
    q.credited_ms = s.ColInt(10);
  }
  return q;
}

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

Roe<void> PaymentStore::PutEndNotice(const HeldEndNotice& notice) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "INSERT OR REPLACE INTO end_notice VALUES (0, ?, ?)");
  if (!s.ok() || s.Int(1, notice.issued_at_ms).Text(2, notice.record).Step() != SQLITE_DONE) {
    return DbError(db_, "cannot store the end notice");
  }
  return {};
}

Roe<std::optional<HeldEndNotice>> PaymentStore::EndNotice() {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT issued_at_ms, record FROM end_notice WHERE k = 0");
  if (!s.ok()) {
    return DbError(db_, "cannot read the end notice");
  }
  const int rc = s.Step();
  if (rc == SQLITE_DONE) {
    return std::optional<HeldEndNotice>();
  }
  if (rc != SQLITE_ROW) {
    return DbError(db_, "cannot read the end notice");
  }
  return std::optional<HeldEndNotice>(HeldEndNotice{.issued_at_ms = s.ColInt(0), .record = s.ColText(1)});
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

Roe<std::vector<std::pair<std::string, int64_t>>> PaymentStore::Paid() {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT account_id, paid_until_ms FROM paid ORDER BY paid_until_ms DESC, account_id");
  if (!s.ok()) {
    return DbError(db_, "cannot read paid time");
  }
  std::vector<std::pair<std::string, int64_t>> paid;
  int rc = SQLITE_ROW;
  while ((rc = s.Step()) == SQLITE_ROW) {
    paid.emplace_back(s.ColText(0), s.ColInt(1));
  }
  if (rc != SQLITE_DONE) {
    return DbError(db_, "cannot read paid time");
  }
  return paid;
}

Roe<void> PaymentStore::PutQuote(const PaymentQuote& q, const PaymentCursor& start) {
  const std::lock_guard<std::mutex> lock(mu_);
  return sqlite::Transaction(db_, kWhat, [&]() -> Roe<void> {
    Stmt c(db_, "INSERT OR IGNORE INTO cursors VALUES (?, ?, ?, ?)");
    if (!c.ok() || c.Text(1, q.network)
                           .Text(2, Dec(q.pay_to))
                           .Int(3, static_cast<int64_t>(start.next_height))
                           .Blob(4, start.last_hash)
                           .Step() != SQLITE_DONE) {
      return DbError(db_, "cannot store a cursor");
    }
    Stmt s(db_, "INSERT INTO quotes VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    if (!s.ok()) {
      return DbError(db_, "cannot store a quote");
    }
    s.Text(1, q.reference)
        .Text(2, q.account_id)
        .Text(3, q.network)
        .Text(4, Dec(q.pay_to))
        .Text(5, Dec(q.amount))
        .Int(6, q.periods)
        .Int(7, q.offer_issued_at_ms)
        .Int(8, q.created_ms)
        .Int(9, q.expires_at_ms)
        .Text(10, Dec(q.received));
    if (q.credited_ms) {
      s.Int(11, *q.credited_ms);
    } else {
      s.Null(11);
    }
    if (s.Step() != SQLITE_DONE) {
      return DbError(db_, "cannot store a quote");
    }
    return {};
  });
}

Roe<std::optional<PaymentQuote>> PaymentStore::Quote(const std::string& reference) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, (std::string("SELECT ") + kQuoteColumns + " FROM quotes WHERE reference = ?").c_str());
  if (!s.ok()) {
    return DbError(db_, "cannot read a quote");
  }
  const int rc = s.Text(1, reference).Step();
  if (rc == SQLITE_DONE) {
    return std::optional<PaymentQuote>();
  }
  if (rc != SQLITE_ROW) {
    return DbError(db_, "cannot read a quote");
  }
  return std::optional<PaymentQuote>(ReadQuote(s));
}

Roe<std::vector<PaymentQuote>> PaymentStore::Quotes(const std::string& account_id) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, (std::string("SELECT ") + kQuoteColumns +
               " FROM quotes WHERE account_id = ? ORDER BY created_ms DESC, rowid DESC")
                  .c_str());
  if (!s.ok()) {
    return DbError(db_, "cannot read the quotes");
  }
  s.Text(1, account_id);
  std::vector<PaymentQuote> quotes;
  int rc = SQLITE_ROW;
  while ((rc = s.Step()) == SQLITE_ROW) {
    quotes.push_back(ReadQuote(s));
  }
  if (rc != SQLITE_DONE) {
    return DbError(db_, "cannot read the quotes");
  }
  return quotes;
}

Roe<std::vector<PaymentQuote>> PaymentStore::AllQuotes() {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, (std::string("SELECT ") + kQuoteColumns + " FROM quotes ORDER BY created_ms DESC, rowid DESC").c_str());
  if (!s.ok()) {
    return DbError(db_, "cannot read the quotes");
  }
  std::vector<PaymentQuote> quotes;
  int rc = SQLITE_ROW;
  while ((rc = s.Step()) == SQLITE_ROW) {
    quotes.push_back(ReadQuote(s));
  }
  if (rc != SQLITE_DONE) {
    return DbError(db_, "cannot read the quotes");
  }
  return quotes;
}

Roe<int64_t> PaymentStore::QuoteCount() {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT COUNT(*) FROM quotes");
  if (!s.ok() || s.Step() != SQLITE_ROW) {
    return DbError(db_, "cannot count the quotes");
  }
  return s.ColInt(0);
}

Roe<PaymentQuoteCounts> PaymentStore::CountQuotes(const int64_t now_ms) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_,
         "SELECT COALESCE(SUM(credited_ms IS NULL AND expires_at_ms > ?1), 0), "
         "COALESCE(SUM(credited_ms IS NOT NULL), 0), "
         "COALESCE(SUM(credited_ms IS NULL AND expires_at_ms <= ?1), 0) FROM quotes");
  if (!s.ok() || s.Int(1, now_ms).Step() != SQLITE_ROW) {
    return DbError(db_, "cannot count the quotes");
  }
  return PaymentQuoteCounts{.pending = s.ColInt(0), .credited = s.ColInt(1), .ended = s.ColInt(2)};
}

Roe<std::vector<PaymentTarget>> PaymentStore::OpenTargets(const int64_t now_ms) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_,
         "SELECT DISTINCT network, pay_to FROM quotes WHERE credited_ms IS NULL AND expires_at_ms >= ? "
         "ORDER BY network, pay_to");
  if (!s.ok()) {
    return DbError(db_, "cannot read the open references");
  }
  s.Int(1, now_ms - kReferenceKeepMs);
  std::vector<PaymentTarget> targets;
  int rc = SQLITE_ROW;
  while ((rc = s.Step()) == SQLITE_ROW) {
    targets.push_back(PaymentTarget{.network = s.ColText(0), .pay_to = ReadDec(s.ColText(1))});
  }
  if (rc != SQLITE_DONE) {
    return DbError(db_, "cannot read the open references");
  }
  return targets;
}

Roe<std::optional<PaymentCursor>> PaymentStore::Cursor(const PaymentTarget& target) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT next_height, last_hash FROM cursors WHERE network = ? AND pay_to = ?");
  if (!s.ok()) {
    return DbError(db_, "cannot read a cursor");
  }
  const int rc = s.Text(1, target.network).Text(2, Dec(target.pay_to)).Step();
  if (rc == SQLITE_DONE) {
    return std::optional<PaymentCursor>();
  }
  if (rc != SQLITE_ROW) {
    return DbError(db_, "cannot read a cursor");
  }
  return std::optional<PaymentCursor>(
      PaymentCursor{.next_height = static_cast<uint64_t>(s.ColInt(0)), .last_hash = s.ColBlob(1)});
}

Roe<void> PaymentStore::PutCursor(const PaymentTarget& target, const PaymentCursor& cursor) {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "INSERT OR REPLACE INTO cursors VALUES (?, ?, ?, ?)");
  if (!s.ok() || s.Text(1, target.network)
                         .Text(2, Dec(target.pay_to))
                         .Int(3, static_cast<int64_t>(cursor.next_height))
                         .Blob(4, cursor.last_hash)
                         .Step() != SQLITE_DONE) {
    return DbError(db_, "cannot store a cursor");
  }
  return {};
}

Roe<std::vector<std::pair<PaymentTarget, PaymentCursor>>> PaymentStore::Cursors() {
  const std::lock_guard<std::mutex> lock(mu_);
  Stmt s(db_, "SELECT network, pay_to, next_height, last_hash FROM cursors ORDER BY network, pay_to");
  if (!s.ok()) {
    return DbError(db_, "cannot read the cursors");
  }
  std::vector<std::pair<PaymentTarget, PaymentCursor>> cursors;
  int rc = SQLITE_ROW;
  while ((rc = s.Step()) == SQLITE_ROW) {
    cursors.emplace_back(PaymentTarget{.network = s.ColText(0), .pay_to = ReadDec(s.ColText(1))},
                         PaymentCursor{.next_height = static_cast<uint64_t>(s.ColInt(2)), .last_hash = s.ColBlob(3)});
  }
  if (rc != SQLITE_DONE) {
    return DbError(db_, "cannot read the cursors");
  }
  return cursors;
}

Roe<std::vector<PaymentCredit>> PaymentStore::Count(const PaymentTarget& target, const std::string& genesis_hash,
                                                    const std::vector<LedgerTransfer>& transfers,
                                                    const PaymentCursor& next, const int64_t now_ms) {
  const std::lock_guard<std::mutex> lock(mu_);
  std::vector<PaymentCredit> credits;
  std::vector<std::pair<std::string, uint64_t>> counted; // (reference, amount): no longer seen once counted
  auto done = sqlite::Transaction(db_, kWhat, [&]() -> Roe<void> {
    const std::string pay_to = Dec(target.pay_to);
    for (const auto& t : transfers) {
      if (!t.is_transfer || t.token_id != 0) {
        continue;
      }
      Stmt find(db_,
                "SELECT account_id, amount, periods, received FROM quotes WHERE reference = ? AND network = ? "
                "AND pay_to = ? AND credited_ms IS NULL AND expires_at_ms >= ?");
      if (!find.ok()) {
        return DbError(db_, "cannot read a quote");
      }
      const int rc =
          find.Text(1, t.meta).Text(2, target.network).Text(3, pay_to).Int(4, now_ms - kReferenceKeepMs).Step();
      if (rc == SQLITE_DONE) {
        continue; // not a reference open for this account: it stays with the provider
      }
      if (rc != SQLITE_ROW) {
        return DbError(db_, "cannot read a quote");
      }
      const std::string account_id = find.ColText(0);
      const uint64_t amount = ReadDec(find.ColText(1));
      const auto periods = static_cast<uint32_t>(find.ColInt(2));
      const uint64_t before = ReadDec(find.ColText(3));

      Stmt count(db_, "INSERT OR IGNORE INTO counted VALUES (?, ?, ?, ?, ?, ?)");
      if (!count.ok() || count.Text(1, target.network)
                                 .Blob(2, genesis_hash)
                                 .Int(3, static_cast<int64_t>(t.height))
                                 .Int(4, static_cast<int64_t>(t.index))
                                 .Text(5, t.meta)
                                 .Text(6, Dec(t.amount))
                                 .Step() != SQLITE_DONE) {
        return DbError(db_, "cannot count a transfer");
      }
      if (sqlite3_changes(db_) == 0) {
        continue; // counted before
      }
      counted.emplace_back(t.meta, t.amount);
      const uint64_t received = t.amount > std::numeric_limits<uint64_t>::max() - before
                                    ? std::numeric_limits<uint64_t>::max()
                                    : before + t.amount;
      const bool credited = received >= amount;
      Stmt update(db_, "UPDATE quotes SET received = ?, credited_ms = ? WHERE reference = ?");
      if (!update.ok()) {
        return DbError(db_, "cannot update a quote");
      }
      update.Text(1, Dec(received));
      if (credited) {
        update.Int(2, now_ms);
      } else {
        update.Null(2);
      }
      if (update.Text(3, t.meta).Step() != SQLITE_DONE) {
        return DbError(db_, "cannot update a quote");
      }
      if (!credited) {
        continue;
      }
      Stmt paid(db_, "SELECT paid_until_ms FROM paid WHERE account_id = ?");
      if (!paid.ok()) {
        return DbError(db_, "cannot read paid time");
      }
      const int prc = paid.Text(1, account_id).Step();
      if (prc != SQLITE_ROW && prc != SQLITE_DONE) {
        return DbError(db_, "cannot read paid time");
      }
      const int64_t from = std::max(now_ms, prc == SQLITE_ROW ? paid.ColInt(0) : int64_t{0});
      const int64_t until = from + static_cast<int64_t>(periods) * kPeriodMs;
      Stmt put(db_, "INSERT OR REPLACE INTO paid VALUES (?, ?)");
      if (!put.ok() || put.Text(1, account_id).Int(2, until).Step() != SQLITE_DONE) {
        return DbError(db_, "cannot store paid time");
      }
      credits.push_back(
          PaymentCredit{.reference = t.meta, .account_id = account_id, .periods = periods, .paid_until_ms = until});
    }
    Stmt cursor(db_, "INSERT OR REPLACE INTO cursors VALUES (?, ?, ?, ?)");
    if (!cursor.ok() || cursor.Text(1, target.network)
                                .Text(2, pay_to)
                                .Int(3, static_cast<int64_t>(next.next_height))
                                .Blob(4, next.last_hash)
                                .Step() != SQLITE_DONE) {
      return DbError(db_, "cannot store a cursor");
    }
    return {};
  });
  if (!done) {
    return done.error();
  }
  for (const auto& [reference, amount] : counted) {
    if (auto it = seen_.find(reference); it != seen_.end()) {
      it->second.seen.amount -= std::min(it->second.seen.amount, amount);
      if (it->second.seen.amount == 0) {
        seen_.erase(it);
      }
    }
  }
  return credits;
}

Roe<void> PaymentStore::Tidy(const int64_t now_ms) {
  const std::lock_guard<std::mutex> lock(mu_);
  return sqlite::Transaction(db_, kWhat, [&]() -> Roe<void> {
    const int64_t kept_from = now_ms - kReferenceKeepMs;
    for (const char* sql :
         {"DELETE FROM counted WHERE reference IN (SELECT reference FROM quotes WHERE expires_at_ms < ?)",
          "DELETE FROM quotes WHERE expires_at_ms < ?",
          "DELETE FROM cursors WHERE NOT EXISTS (SELECT 1 FROM quotes q WHERE q.network = "
          "cursors.network AND q.pay_to = cursors.pay_to AND q.credited_ms IS NULL AND "
          "q.expires_at_ms >= ?)"}) {
      Stmt s(db_, sql);
      if (!s.ok() || s.Int(1, kept_from).Step() != SQLITE_DONE) {
        return DbError(db_, "cannot drop ended references");
      }
    }
    return {};
  });
}

Roe<void> PaymentStore::PutSeen(const PaymentTarget& target, const std::vector<LedgerTransfer>& tail) {
  const std::lock_guard<std::mutex> lock(mu_);
  std::map<std::string, PaymentSeen> by_reference;
  for (const auto& t : tail) {
    if (!t.is_transfer || t.token_id != 0) {
      continue;
    }
    Stmt open(db_, "SELECT 1 FROM quotes WHERE reference = ? AND network = ? AND pay_to = ? AND credited_ms IS NULL");
    if (!open.ok()) {
      return DbError(db_, "cannot read a quote");
    }
    const int rc = open.Text(1, t.meta).Text(2, target.network).Text(3, Dec(target.pay_to)).Step();
    if (rc == SQLITE_DONE) {
      continue; // not a reference open for this account
    }
    if (rc != SQLITE_ROW) {
      return DbError(db_, "cannot read a quote");
    }
    PaymentSeen& seen = by_reference[t.meta];
    seen.amount = t.amount > std::numeric_limits<uint64_t>::max() - seen.amount ? std::numeric_limits<uint64_t>::max()
                                                                                : seen.amount + t.amount;
    seen.final_at_s = std::max(seen.final_at_s, t.final_at_s);
  }
  std::erase_if(seen_, [&](const auto& e) { return e.second.target == target; });
  for (auto& [reference, seen] : by_reference) {
    seen_[reference] = SeenEntry{.target = target, .seen = seen};
  }
  return {};
}

void PaymentStore::ClearSeen(const PaymentTarget& target) {
  const std::lock_guard<std::mutex> lock(mu_);
  std::erase_if(seen_, [&](const auto& e) { return e.second.target == target; });
}

std::optional<PaymentSeen> PaymentStore::Seen(const std::string& reference) const {
  const std::lock_guard<std::mutex> lock(mu_);
  if (auto it = seen_.find(reference); it != seen_.end()) {
    return it->second.seen;
  }
  return std::nullopt;
}

Roe<int64_t> PaymentStore::AdmittedUntil(const std::string& account_id, const int64_t now_ms) {
  auto quotes = Quotes(account_id);
  if (!quotes) {
    return quotes.error();
  }
  int64_t until = 0;
  for (const PaymentQuote& q : *quotes) {
    if (const auto seen = Seen(q.reference)) {
      until = std::max(until, relay::AdmittedUntil(q, *seen, now_ms));
    }
  }
  return until;
}

int64_t AdmittedUntil(const PaymentQuote& quote, const PaymentSeen& seen, const int64_t now_ms) {
  if (quote.credited_ms || seen.amount == 0 || now_ms > quote.expires_at_ms + kReferenceKeepMs) {
    return 0;
  }
  const uint64_t together = seen.amount > std::numeric_limits<uint64_t>::max() - quote.received
                                ? std::numeric_limits<uint64_t>::max()
                                : quote.received + seen.amount;
  if (together < quote.amount) {
    return 0;
  }
  const int64_t until = seen.final_at_s * 1000 + kAdmittedPastFinalMs;
  return until > now_ms ? until : 0;
}

} // namespace pp::node::relay
