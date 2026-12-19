#pragma once

#include "common/Error.h"

#include <sqlite3.h>

#include <cstdint>
#include <functional>
#include <string>

#include "node/Names.h"

/**
 * What the SQLite stores of the relay role (RegistrationStore, PaymentStore) and of the services above it (the store's
 * StoreDb) share: a prepared statement, a script, and opening a store's file with its schema version checked
 * (projects/node-services SV007: `<work dir>/<file>`, 0600 in a 0700 folder; a newer schema is refused untouched,
 * NR001). Its users link SQLite themselves.
 */
namespace pp::node::relay::sqlite {
using namespace ::pp::core;

class Stmt {
public:
  Stmt(sqlite3* db, const char* sql) { rc_ = sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr); }
  ~Stmt() { sqlite3_finalize(stmt_); }
  Stmt(const Stmt&) = delete;
  Stmt& operator=(const Stmt&) = delete;
  bool ok() const { return rc_ == SQLITE_OK && stmt_; }
  Stmt& Text(int i, const std::string& v) {
    sqlite3_bind_text(stmt_, i, v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
    return *this;
  }
  Stmt& Int(int i, int64_t v) {
    sqlite3_bind_int64(stmt_, i, v);
    return *this;
  }
  Stmt& Blob(int i, const std::string& v) {
    sqlite3_bind_blob(stmt_, i, v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
    return *this;
  }
  Stmt& Null(int i) {
    sqlite3_bind_null(stmt_, i);
    return *this;
  }
  int Step() { return sqlite3_step(stmt_); }
  /** For a statement run once per row: clears its bindings' use, keeping the bindings. */
  void Reset() { sqlite3_reset(stmt_); }
  int64_t ColInt(int i) const { return sqlite3_column_int64(stmt_, i); }
  std::string ColText(int i) const {
    const auto* p = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, i));
    return p ? std::string(p, static_cast<size_t>(sqlite3_column_bytes(stmt_, i))) : std::string();
  }
  std::string ColBlob(int i) const {
    const auto* p = static_cast<const char*>(sqlite3_column_blob(stmt_, i));
    return p ? std::string(p, static_cast<size_t>(sqlite3_column_bytes(stmt_, i))) : std::string();
  }
  bool ColNull(int i) const { return sqlite3_column_type(stmt_, i) == SQLITE_NULL; }

private:
  sqlite3_stmt* stmt_ = nullptr;
  int rc_ = SQLITE_ERROR;
};

/** `<what>: <doing>: <sqlite's message>`. */
Error DbError(sqlite3* db, const std::string& what, const std::string& doing);

/** Runs a script; its error names `what` (the store). */
Roe<void> Exec(sqlite3* db, const std::string& what, const char* sql);

/** Runs `body` in one transaction (BEGIN IMMEDIATE): committed when it succeeds, else rolled back. */
Roe<void> Transaction(sqlite3* db, const std::string& what, const std::function<Roe<void>()>& body);

/** How a store's schema is made: `from` is the file's version (0: new), to the store's version, in one transaction. */
using Migrate = std::function<Roe<void>(sqlite3* db, int from)>;

/**
 * Opens `<dir>/<file_name>`: the folder made 0700 when new, the file 0600, WAL, a 5 s busy timeout; a schema newer than
 * `version` is refused untouched, an older one (0 when new) is brought to it by `migrate`. The caller owns the handle.
 */
Roe<sqlite3*> OpenStore(const std::string& what, const std::string& dir, const std::string& file_name, int version,
                        const Migrate& migrate);

} // namespace pp::node::relay::sqlite
