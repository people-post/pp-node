#pragma once

/** Tests only: SQLite's own check of a store's file, as the next start finds it. */

#include <sqlite3.h>

#include <string>

namespace pp::node::testing {

/** SQLite's own check of the database at `path`: "ok" when whole, else what it found. */
inline std::string SqliteIntegrity(const std::string& path) {
  sqlite3* db = nullptr;
  if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
    sqlite3_close(db);
    return "cannot open " + path;
  }
  std::string found = "no answer";
  sqlite3_stmt* check = nullptr;
  if (sqlite3_prepare_v2(db, "PRAGMA integrity_check", -1, &check, nullptr) == SQLITE_OK &&
      sqlite3_step(check) == SQLITE_ROW) {
    found = reinterpret_cast<const char*>(sqlite3_column_text(check, 0));
  }
  sqlite3_finalize(check);
  sqlite3_close(db);
  return found;
}

} // namespace pp::node::testing
