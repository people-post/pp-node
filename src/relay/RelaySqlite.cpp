#include "node/relay/RelaySqlite.h"

#include <filesystem>

namespace pp::node::relay::sqlite {
using namespace ::pp::core;
namespace {

void Restrict(const std::filesystem::path& path, const std::filesystem::perms perms) {
  std::error_code ec;
  std::filesystem::permissions(path, perms, std::filesystem::perm_options::replace, ec);
}

} // namespace

Error DbError(sqlite3* db, const std::string& what, const std::string& doing) {
  return Error(what + ": " + doing + ": " + sqlite3_errmsg(db));
}

Roe<void> Exec(sqlite3* db, const std::string& what, const char* sql) {
  char* message = nullptr;
  if (sqlite3_exec(db, sql, nullptr, nullptr, &message) != SQLITE_OK) {
    std::string text = message ? message : "error";
    sqlite3_free(message);
    return Error(what + ": " + text);
  }
  return {};
}

Roe<sqlite3*> OpenStore(const std::string& what, const std::string& dir, const std::string& file_name,
                        const int version, const Migrate& migrate) {
  namespace fs = std::filesystem;
  std::error_code ec;
  const bool made = !fs::exists(dir, ec);
  fs::create_directories(dir, ec);
  if (ec) {
    return Error(what + ": cannot create " + dir + ": " + ec.message());
  }
  if (made) {
    Restrict(dir, fs::perms::owner_all);
  }
  const std::string path = (fs::path(dir) / file_name).string();
  sqlite3* db = nullptr;
  if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
    Error error = db ? DbError(db, what, "cannot open " + path) : Error(what + ": cannot open " + path);
    sqlite3_close(db);
    return error;
  }
  // Closed on every early return below; released to the caller at the end.
  struct Close {
    sqlite3* db;
    ~Close() { sqlite3_close(db); }
  } close{db};
  Restrict(path, fs::perms::owner_read | fs::perms::owner_write);
  sqlite3_busy_timeout(db, 5000);
  int found = 0;
  {
    Stmt s(db, "PRAGMA user_version");
    if (!s.ok() || s.Step() != SQLITE_ROW) {
      return DbError(db, what, "cannot read the schema version of " + path);
    }
    found = static_cast<int>(s.ColInt(0));
  }
  if (found > version) {
    return Error(what + ": " + path + " is from a newer pp-node (schema " + std::to_string(found) + ", this one " +
                 std::to_string(version) + "); it is left as it is: run that build, or move the file aside");
  }
  if (auto r = Exec(db, what, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;"); !r) {
    return r.error();
  }
  if (found < version) {
    auto made_schema = Transaction(db, what, [&]() -> Roe<void> {
      if (auto r = migrate(db, found); !r) {
        return r;
      }
      return Exec(db, what, ("PRAGMA user_version=" + std::to_string(version)).c_str());
    });
    if (!made_schema) {
      return made_schema.error();
    }
  }
  close.db = nullptr;
  return db;
}

Roe<void> Transaction(sqlite3* db, const std::string& what, const std::function<Roe<void>()>& body) {
  if (auto r = Exec(db, what, "BEGIN IMMEDIATE"); !r) {
    return r;
  }
  auto done = body();
  if (!done) {
    (void)Exec(db, what, "ROLLBACK");
    return done;
  }
  return Exec(db, what, "COMMIT");
}

} // namespace pp::node::relay::sqlite
