// The relay role's store (projects/node-services SV007): schema 1 moves to 2 in place (what admitted a registration,
// and the provider receipt revokes held), a newer schema is refused untouched (NR001), and a receipt revoke is kept as
// the highest per (provider, account) for 30 days (pp-specs PROVIDER_RECEIPT.md § Revoke).

#include "node/relay/RegistrationStore.h"

#include <gtest/gtest.h>
#include <sqlite3.h>

#include <chrono>
#include <filesystem>
#include <string>

#include "../../testing/KilledWhileWriting.h"
#include "../../testing/SqliteIntegrity.h"
#include "node/Names.h"

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

using namespace pp::node;
namespace fs = std::filesystem;

namespace {

constexpr int64_t kNow = 1796169600000; // 2026-12-02
constexpr int64_t kDay = 24LL * 60 * 60 * 1000;

/** Schema 1 as pp-node #13 wrote it, with one registration. */
constexpr const char* kSchema1 = R"sql(
CREATE TABLE challenges (challenge TEXT PRIMARY KEY, public_key TEXT NOT NULL, kem_public_key TEXT NOT NULL,
  nickname TEXT NOT NULL, expires_at_ms INTEGER NOT NULL);
CREATE TABLE registrations (account_id TEXT PRIMARY KEY, registration_id TEXT NOT NULL, public_key TEXT NOT NULL,
  kem_public_key TEXT NOT NULL, kem_binding TEXT NOT NULL, nickname TEXT NOT NULL, account_card TEXT NOT NULL,
  registered_at_ms INTEGER NOT NULL, expires_at_ms INTEGER NOT NULL, collect_only INTEGER NOT NULL);
CREATE TABLE revocations (invitee TEXT PRIMARY KEY, revoked_at_ms INTEGER NOT NULL);
INSERT INTO registrations VALUES ('account:a', 'r1', 'key', 'kem', '', 'n', '', 1796169500000, 1803945600000, 0);
PRAGMA user_version=1;
)sql";

class RegistrationStoreTest : public ::testing::Test {
protected:
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }
  std::string Path() const { return (dir_ / relay::RegistrationStore::kFileName).string(); }
  void Exec(const char* sql) {
    fs::create_directories(dir_);
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(Path().c_str(), &db), SQLITE_OK);
    ASSERT_EQ(sqlite3_exec(db, sql, nullptr, nullptr, nullptr), SQLITE_OK) << sqlite3_errmsg(db);
    sqlite3_close(db);
  }
  int Version() {
    sqlite3* db = nullptr;
    EXPECT_EQ(sqlite3_open(Path().c_str(), &db), SQLITE_OK);
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &stmt, nullptr);
    const int version = sqlite3_step(stmt) == SQLITE_ROW ? sqlite3_column_int(stmt, 0) : -1;
    sqlite3_finalize(stmt);
    sqlite3_close(db);
    return version;
  }
  std::unique_ptr<relay::RegistrationStore> Open() {
    auto store = relay::RegistrationStore::Open(dir_.string(), [this] { return now_; });
    EXPECT_TRUE(store) << store.error().message;
    return store ? std::move(*store) : nullptr;
  }

  fs::path dir_ = fs::temp_directory_path() /
                  ("pp-relay-store-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  int64_t now_ = kNow;
};

} // namespace

TEST_F(RegistrationStoreTest, SchemaOneMovesToTwoKeepingItsRegistrations) {
  Exec(kSchema1);
  auto store = Open();
  ASSERT_NE(store, nullptr);
  EXPECT_EQ(Version(), relay::RegistrationStore::kSchemaVersion);
  const auto held = store->GetRegistration("account:a");
  ASSERT_TRUE(held && *held);
  EXPECT_EQ((*held)->registration_id, "r1");
  EXPECT_EQ((*held)->admitted_at_ms, 0) << "unknown: any revoke ends it";

  EXPECT_EQ((*held)->admitted_until_ms, 0);

  relay::Registration again = **held;
  again.admitted_at_ms = kNow;
  again.admitted_until_ms = kNow + 90 * kDay;
  ASSERT_TRUE(store->PutRegistration(again));
  EXPECT_EQ((*store->GetRegistration("account:a"))->admitted_at_ms, kNow);
  EXPECT_EQ((*store->GetRegistration("account:a"))->admitted_until_ms, kNow + 90 * kDay);
  ASSERT_TRUE(store->ExtendRegistration("account:a", "another", kNow + 100 * kDay));
  EXPECT_EQ((*store->GetRegistration("account:a"))->expires_at_ms, again.expires_at_ms) << "another registration's";
  ASSERT_TRUE(store->ExtendRegistration("account:a", "r1", kNow));
  EXPECT_EQ((*store->GetRegistration("account:a"))->expires_at_ms, again.expires_at_ms) << "never earlier";
  ASSERT_TRUE(store->ExtendRegistration("account:a", "r1", kNow + 100 * kDay));
  EXPECT_EQ((*store->GetRegistration("account:a"))->expires_at_ms, kNow + 100 * kDay);
  ASSERT_TRUE(store->PutReceiptRevoke({.provider = "account:p", .account_id = "account:a", .revoked_at_ms = kNow}));
  EXPECT_EQ(store->ReceiptRevokes()->size(), 1u);
}

TEST_F(RegistrationStoreTest, ANewerSchemaIsRefusedUntouched) {
  Exec("CREATE TABLE later (x INTEGER); PRAGMA user_version=3;");
  EXPECT_FALSE(relay::RegistrationStore::Open(dir_.string(), [this] { return now_; }));
  EXPECT_EQ(Version(), 3);
}

TEST_F(RegistrationStoreTest, ARevocationOnlyMovesForward) {
  auto store = Open();
  ASSERT_NE(store, nullptr);
  EXPECT_EQ(store->RevokedAt("account:a").value(), 0) << "never revoked";
  ASSERT_TRUE(store->PutRevocation("account:a", kNow));
  EXPECT_EQ(store->RevokedAt("account:a").value(), kNow);
  ASSERT_TRUE(store->PutRevocation("account:a", kNow - 1));
  EXPECT_EQ(store->RevokedAt("account:a").value(), kNow) << "an earlier time is not kept";
  ASSERT_TRUE(store->PutRevocation("account:a", kNow + 1));
  EXPECT_EQ(store->RevokedAt("account:a").value(), kNow + 1);
  EXPECT_EQ(store->RevokedAt("account:b").value(), 0) << "per account";
}

TEST_F(RegistrationStoreTest, AReceiptRevokeIsTheHighestHeldFor30Days) {
  auto store = Open();
  ASSERT_NE(store, nullptr);
  const relay::HeldReceiptRevoke first{
      .provider = "account:p", .account_id = "account:a", .revoked_at_ms = kNow, .record = "{\"n\":1}"};
  EXPECT_TRUE(*store->PutReceiptRevoke(first));
  EXPECT_FALSE(*store->PutReceiptRevoke(first)) << "twice changes nothing";
  relay::HeldReceiptRevoke older = first;
  older.revoked_at_ms = kNow - 1;
  older.record = "{\"n\":0}";
  EXPECT_FALSE(*store->PutReceiptRevoke(older)) << "a lower revoked_at is not kept";
  relay::HeldReceiptRevoke newer = first;
  newer.revoked_at_ms = kNow + 1;
  newer.record = "{\"n\":2}";
  EXPECT_TRUE(*store->PutReceiptRevoke(newer));
  relay::HeldReceiptRevoke another = first;
  another.account_id = "account:b";
  EXPECT_TRUE(*store->PutReceiptRevoke(another));

  auto held = store->ReceiptRevokes();
  ASSERT_TRUE(held);
  ASSERT_EQ(held->size(), 2u);
  EXPECT_EQ((*held)[0].record, "{\"n\":2}");
  EXPECT_EQ((*held)[0].revoked_at_ms, kNow + 1);

  now_ = kNow + 30 * kDay;
  ASSERT_TRUE(store->Expire());
  ASSERT_EQ(store->ReceiptRevokes()->size(), 1u) << "account:b's ended: every receipt it could refuse has expired";
  EXPECT_EQ((*store->ReceiptRevokes())[0].account_id, "account:a");
  now_ = kNow + 30 * kDay + 1;
  ASSERT_TRUE(store->Expire());
  EXPECT_TRUE(store->ReceiptRevokes()->empty());
}

TEST_F(RegistrationStoreTest, AProcessEndedMidPutLeavesEveryRegistrationWholeForTheNextStart) {
#if defined(_WIN32)
  GTEST_SKIP() << "POSIX: the child process is forked";
#else
  ASSERT_NE(Open(), nullptr);
  const std::string card(2048, 'c');
  const bool killed = pp::node::testing::KilledWhileWriting(
      [&] {
        auto opened = relay::RegistrationStore::Open(dir_.string(), [this] { return now_; });
        if (!opened) {
          return;
        }
        for (uint64_t i = 0;; ++i) {
          relay::Registration r;
          r.account_id = "account:" + std::to_string(i);
          r.registration_id = "r" + std::to_string(i);
          r.public_key = "key";
          r.kem_public_key = "kem";
          r.nickname = "n";
          r.account_card = card;
          r.registered_at_ms = kNow;
          r.expires_at_ms = kNow + 90 * kDay;
          (void)(*opened)->PutRegistration(r);
        }
      },
      std::chrono::milliseconds(400));
  ASSERT_TRUE(killed) << "the writer ended before the kill";
  EXPECT_EQ(pp::node::testing::SqliteIntegrity(Path()), "ok");

  auto store = Open();
  ASSERT_NE(store, nullptr);
  auto kept = store->ListRegistrations();
  ASSERT_TRUE(kept);
  ASSERT_FALSE(kept->empty()) << "nothing was written before the kill";
  for (const auto& r : *kept) {
    EXPECT_EQ(r.registration_id, "r" + r.account_id.substr(std::string("account:").size()));
    EXPECT_EQ(r.account_card, card) << r.account_id << " is not whole";
    EXPECT_EQ(r.expires_at_ms, kNow + 90 * kDay);
  }
  auto count = store->CountRegistrations();
  ASSERT_TRUE(count);
  EXPECT_EQ(*count, static_cast<int64_t>(kept->size()));
#endif
}
