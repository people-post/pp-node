#include "node/mailbox/MailboxStore.h"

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
using mailbox::MailboxStore;
using mailbox::MailRecord;

namespace {

constexpr int64_t kDay = 24LL * 60 * 60 * 1000;

class MailboxStoreTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("pp-mailbox-store-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  }
  void TearDown() override {
    store_.reset();
    std::filesystem::remove_all(dir_);
  }

  MailboxStore& Open(mailbox::MailboxLimits limits = {}) {
    store_.reset();
    auto opened = MailboxStore::Open(dir_.string(), limits, [this] { return now_; });
    EXPECT_TRUE(static_cast<bool>(opened)) << (opened ? "" : opened.error().message);
    store_ = std::move(*opened);
    return *store_;
  }

  static MailRecord Record(const std::string& sender, const std::string& stream, uint64_t index_key, size_t size = 10) {
    MailRecord r;
    r.sender_account_id = sender;
    r.stream_id = stream;
    r.index_key = index_key;
    r.body.assign(size, 0x5a);
    return r;
  }

  std::filesystem::path dir_;
  int64_t now_ = 1'764'201'600'000;
  std::unique_ptr<MailboxStore> store_;
};

} // namespace

TEST_F(MailboxStoreTest, APutIsPolledInOrderAndTheCursorMovesOn) {
  auto& store = Open();
  for (uint64_t i = 1; i <= 3; ++i) {
    const auto put = store.Put("account:bob", Record("account:alice", "s1", i));
    ASSERT_TRUE(static_cast<bool>(put));
    EXPECT_EQ(put->outcome, MailboxStore::PutOutcome::Stored);
    EXPECT_EQ(put->seq, i);
  }
  auto page = store.Poll("account:bob", 0, 2, 1 << 20);
  ASSERT_TRUE(static_cast<bool>(page));
  ASSERT_EQ(page->records.size(), 2u);
  EXPECT_EQ(page->records[0].index_key, 1u);
  EXPECT_EQ(page->records[0].created_at_ms, now_);
  EXPECT_EQ(page->records[0].expires_at_ms, now_ + 7 * kDay);
  EXPECT_TRUE(page->more);
  page = store.Poll("account:bob", page->next_after, 2, 1 << 20);
  ASSERT_EQ(page->records.size(), 1u);
  EXPECT_EQ(page->records[0].seq, 3u);
  EXPECT_FALSE(page->more);
  EXPECT_TRUE(store.Poll("account:carol", 0, 10, 1 << 20)->records.empty()) << "mailboxes are apart";
}

TEST_F(MailboxStoreTest, APageStopsAfterTheRecordThatCrossesItsBytes) {
  auto& store = Open();
  for (uint64_t i = 1; i <= 3; ++i) {
    ASSERT_TRUE(static_cast<bool>(store.Put("account:bob", Record("account:alice", "s1", i, 100))));
  }
  const auto page = store.Poll("account:bob", 0, 10, 150);
  ASSERT_EQ(page->records.size(), 2u);
  EXPECT_TRUE(page->more);
}

TEST_F(MailboxStoreTest, ALiveKeyIsStoredOnceAndAnExpiredOneAgain) {
  auto& store = Open();
  ASSERT_EQ(store.Put("account:bob", Record("account:alice", "s1", 7), 60'000)->outcome,
            MailboxStore::PutOutcome::Stored);
  EXPECT_EQ(store.Put("account:bob", Record("account:alice", "s1", 7))->outcome, MailboxStore::PutOutcome::Duplicate);
  EXPECT_EQ(store.Put("account:bob", Record("account:alice", "s2", 7))->outcome, MailboxStore::PutOutcome::Stored)
      << "another stream";
  now_ += 61'000;
  EXPECT_EQ(store.Put("account:bob", Record("account:alice", "s1", 7))->outcome, MailboxStore::PutOutcome::Stored);
}

TEST_F(MailboxStoreTest, TheSendersTtlAndUrgentShortenRetentionNeverLengthen) {
  auto& store = Open();
  ASSERT_TRUE(static_cast<bool>(store.Put("account:bob", Record("account:a", "s", 1), 1000)));
  ASSERT_TRUE(static_cast<bool>(store.Put("account:bob", Record("account:a", "s", 2), 3600'000)));
  ASSERT_TRUE(static_cast<bool>(store.Put("account:bob", Record("account:a", "s", 3), 30 * kDay)));
  MailRecord urgent = Record("account:a", "s", 4);
  urgent.urgent = true;
  ASSERT_TRUE(static_cast<bool>(store.Put("account:bob", urgent)));
  const auto page = store.Poll("account:bob", 0, 10, 1 << 20);
  ASSERT_EQ(page->records.size(), 4u);
  EXPECT_EQ(page->records[0].expires_at_ms - now_, MailboxStore::kMinTtlMs) << "at least a minute";
  EXPECT_EQ(page->records[1].expires_at_ms - now_, 3600'000);
  EXPECT_EQ(page->records[2].expires_at_ms - now_, 7 * kDay) << "never past the relay's retention";
  EXPECT_EQ(page->records[3].expires_at_ms - now_, MailboxStore::kUrgentRetentionMs);
}

// NR007: past a limit, with nothing read, the relay takes nothing new (busy); unread mail is never dropped.
TEST_F(MailboxStoreTest, AFullMailboxWithNothingReadTakesNothingNew) {
  mailbox::MailboxLimits limits;
  limits.max_records = 2;
  limits.max_bytes = 250;
  auto& store = Open(limits);
  ASSERT_EQ(store.Put("account:bob", Record("account:a", "s", 1, 100))->outcome, MailboxStore::PutOutcome::Stored);
  EXPECT_EQ(store.Put("account:bob", Record("account:a", "s", 2, 200))->outcome, MailboxStore::PutOutcome::FullBytes);
  ASSERT_EQ(store.Put("account:bob", Record("account:a", "s", 3, 100))->outcome, MailboxStore::PutOutcome::Stored);
  EXPECT_EQ(store.Put("account:bob", Record("account:a", "s", 4, 1))->outcome, MailboxStore::PutOutcome::FullRecords);
  EXPECT_EQ(store.Poll("account:bob", 0, 10, 1 << 20)->records.front().index_key, 1u) << "the oldest stays";
  EXPECT_EQ(store.UsageOf("account:bob")->records, 2);
  EXPECT_EQ(store.UsageOf("account:bob")->bytes, 200);
  EXPECT_EQ(store.Put("account:carol", Record("account:a", "s", 1, 100))->outcome, MailboxStore::PutOutcome::Stored)
      << "limits are per account";
}

// pp-specs NODE_RELAY_RECORDS § Offer: the read mark rises only, and never past what the mailbox holds.
TEST_F(MailboxStoreTest, TheReadMarkOnlyRisesAndStopsAtWhatTheMailboxHolds) {
  auto& store = Open();
  EXPECT_EQ(*store.Ack("account:bob", 5), 0u) << "no mailbox: nothing to mark";
  for (uint64_t i = 1; i <= 3; ++i) {
    ASSERT_TRUE(static_cast<bool>(store.Put("account:bob", Record("account:a", "s", i))));
  }
  EXPECT_EQ(*store.Ack("account:bob", 2), 2u);
  EXPECT_EQ(*store.Ack("account:bob", 1), 2u) << "a lagging device's lower cursor changes nothing";
  EXPECT_EQ(*store.Ack("account:bob", 0), 2u) << "a cursor it cannot read marks nothing";
  EXPECT_EQ(*store.Ack("account:bob", 1000), 3u) << "a cursor ahead marks only what the mailbox holds";
  EXPECT_EQ(*store.Ack("account:bob", UINT64_MAX), 3u);
  ASSERT_EQ(store.Put("account:bob", Record("account:a", "s", 4))->seq, 4u);
  EXPECT_EQ(*store.Ack("account:carol", 3), 0u) << "per account";
  EXPECT_EQ(store.Poll("account:bob", 0, 10, 1 << 20)->records.size(), 4u) << "a mark deletes nothing";
}

// pp-specs NODE_RELAY_RECORDS § Offer: a full mailbox makes room from read records, oldest first, only as needed.
TEST_F(MailboxStoreTest, ReadRecordsMakeRoomOldestFirstAndOnlyAsMuchAsNeeded) {
  mailbox::MailboxLimits limits;
  limits.max_records = 4;
  limits.max_bytes = 1000;
  auto& store = Open(limits);
  for (uint64_t i = 1; i <= 4; ++i) {
    ASSERT_EQ(store.Put("account:bob", Record("account:a", "s", i, 100))->outcome, MailboxStore::PutOutcome::Stored);
  }
  ASSERT_EQ(*store.Ack("account:bob", 3), 3u);

  auto put = store.Put("account:bob", Record("account:a", "s", 5, 100));
  ASSERT_EQ(put->outcome, MailboxStore::PutOutcome::Stored);
  EXPECT_EQ(put->made_room, 1) << "one record past max_records: one read record goes";
  auto page = store.Poll("account:bob", 0, 10, 1 << 20);
  ASSERT_EQ(page->records.size(), 4u);
  EXPECT_EQ(page->records.front().seq, 2u) << "the oldest read one";

  put = store.Put("account:bob", Record("account:a", "s", 6, 750));
  ASSERT_EQ(put->outcome, MailboxStore::PutOutcome::Stored);
  EXPECT_EQ(put->made_room, 2) << "150 bytes past max_bytes: both read records left go, 100 bytes each";
  page = store.Poll("account:bob", 0, 10, 1 << 20);
  ASSERT_EQ(page->records.size(), 3u);
  EXPECT_EQ(page->records.front().seq, 4u) << "unread records stay";

  const auto refused = store.Put("account:bob", Record("account:a", "s", 7, 200));
  EXPECT_EQ(refused->outcome, MailboxStore::PutOutcome::FullBytes) << "unread records alone fill it";
  EXPECT_EQ(refused->made_room, 0);
  EXPECT_EQ(store.UsageOf("account:bob")->records, 3) << "nothing removed for a refused send";

  ASSERT_EQ(*store.Ack("account:bob", 5), 5u);
  EXPECT_EQ(store.Put("account:bob", Record("account:a", "s", 7, 400))->outcome, MailboxStore::PutOutcome::FullBytes)
      << "all or nothing: 200 read bytes cannot make the 350 it needs";
  EXPECT_EQ(store.UsageOf("account:bob")->records, 3);
  EXPECT_EQ(store.Put("account:bob", Record("account:a", "s", 1, 1))->outcome, MailboxStore::PutOutcome::Stored)
      << "a record made room for is stored again when sent again";
}

// The node's budget makes room from the recipient's read records only, never another account's.
TEST_F(MailboxStoreTest, TheNodesBudgetMakesRoomFromTheRecipientsReadRecordsOnly) {
  mailbox::MailboxLimits limits;
  limits.max_total_bytes = 300;
  auto& store = Open(limits);
  ASSERT_EQ(store.Put("account:a", Record("account:s", "s", 1, 100))->outcome, MailboxStore::PutOutcome::Stored);
  ASSERT_EQ(store.Put("account:b", Record("account:s", "s", 1, 100))->outcome, MailboxStore::PutOutcome::Stored);
  ASSERT_EQ(store.Put("account:b", Record("account:s", "s", 2, 100))->outcome, MailboxStore::PutOutcome::Stored);
  ASSERT_EQ(*store.Ack("account:a", 1), 1u);
  EXPECT_EQ(store.Put("account:b", Record("account:s", "s", 3, 100))->outcome, MailboxStore::PutOutcome::FullNode)
      << "account a's read record is not b's to remove";
  ASSERT_EQ(*store.Ack("account:b", 1), 1u);
  const auto put = store.Put("account:b", Record("account:s", "s", 3, 100));
  ASSERT_EQ(put->outcome, MailboxStore::PutOutcome::Stored);
  EXPECT_EQ(put->made_room, 1);
  EXPECT_EQ(store.UsageOf("account:a")->records, 1);
}

// NR001's data-folder rules: a schema 1 mailbox opens as schema 2 with its records kept and none of them read.
TEST_F(MailboxStoreTest, ASchemaOneMailboxOpensWithNothingRead) {
  std::filesystem::create_directories(dir_);
  sqlite3* db = nullptr;
  ASSERT_EQ(sqlite3_open((dir_ / MailboxStore::kFileName).string().c_str(), &db), SQLITE_OK);
  const char* schema1 =
      "CREATE TABLE mailboxes (account_id TEXT PRIMARY KEY, last_seq INTEGER NOT NULL);"
      "CREATE TABLE records (recipient TEXT NOT NULL, seq INTEGER NOT NULL, sender TEXT NOT NULL, stream_id TEXT NOT "
      "NULL, index_key INTEGER NOT NULL, body BLOB NOT NULL, urgent INTEGER NOT NULL, created_at_ms INTEGER NOT NULL, "
      "expires_at_ms INTEGER NOT NULL, PRIMARY KEY (recipient, seq)) WITHOUT ROWID;"
      "CREATE UNIQUE INDEX records_stream ON records (recipient, sender, stream_id, index_key);"
      "CREATE INDEX records_expiry ON records (expires_at_ms);"
      "CREATE INDEX records_created ON records (recipient, created_at_ms);"
      "INSERT INTO mailboxes VALUES ('account:bob', 7);"
      "INSERT INTO records VALUES ('account:bob', 7, 'account:a', 's', 1, x'5a', 0, 1764201600000, 1864201600000);"
      "PRAGMA user_version=1;";
  ASSERT_EQ(sqlite3_exec(db, schema1, nullptr, nullptr, nullptr), SQLITE_OK);
  sqlite3_close(db);

  mailbox::MailboxLimits limits;
  limits.max_records = 1;
  auto& store = Open(limits);
  EXPECT_EQ(store.Poll("account:bob", 0, 10, 1 << 20)->records.size(), 1u) << "kept";
  EXPECT_EQ(store.Put("account:bob", Record("account:a", "s", 2))->outcome, MailboxStore::PutOutcome::FullRecords)
      << "nothing read yet";
  EXPECT_EQ(*store.Ack("account:bob", 7), 7u);
  EXPECT_EQ(store.Put("account:bob", Record("account:a", "s", 2))->seq, 8u);
}

TEST_F(MailboxStoreTest, StreamHistoryByIndexKeyBothWays) {
  auto& store = Open();
  for (uint64_t i = 1; i <= 5; ++i) {
    ASSERT_TRUE(static_cast<bool>(store.Put("account:bob", Record("account:alice", "s1", i * 10))));
  }
  ASSERT_TRUE(static_cast<bool>(store.Put("account:bob", Record("account:eve", "s1", 25))));
  MailboxStore::StreamQuery q;
  q.sender_account_id = "account:alice";
  q.stream_id = "s1";
  q.min_index_key = 20;
  q.max_index_key = 40;
  auto page = store.Stream("account:bob", q);
  ASSERT_EQ(page->records.size(), 3u);
  EXPECT_EQ(page->records[0].index_key, 20u);
  EXPECT_FALSE(page->more);
  q.descending = true;
  q.limit = 2;
  page = store.Stream("account:bob", q);
  ASSERT_EQ(page->records.size(), 2u);
  EXPECT_EQ(page->records[0].index_key, 40u);
  EXPECT_TRUE(page->more);
}

TEST_F(MailboxStoreTest, ClearAndDeleteKeepTheMailboxOrder) {
  auto& store = Open();
  ASSERT_TRUE(static_cast<bool>(store.Put("account:bob", Record("account:a", "s", 1))));
  now_ += 1000;
  ASSERT_TRUE(static_cast<bool>(store.Put("account:bob", Record("account:a", "s", 2))));
  EXPECT_EQ(*store.ClearBefore("account:bob", now_), 1);
  EXPECT_EQ(*store.DeleteMailbox("account:bob"), 1);
  const auto put = store.Put("account:bob", Record("account:a", "s", 3));
  EXPECT_EQ(put->seq, 3u) << "a device's cursor never points past a reused seq";
}

// NR001's data-folder rule 2: a mailbox back after a build without it serves nothing past its time.
TEST_F(MailboxStoreTest, OpeningExpiresWhatIsDue) {
  {
    auto& store = Open();
    ASSERT_TRUE(static_cast<bool>(store.Put("account:bob", Record("account:a", "s", 1), 60'000)));
    ASSERT_TRUE(static_cast<bool>(store.Put("account:bob", Record("account:a", "s", 2))));
  }
  now_ += 2 * 60'000;
  auto& store = Open();
  sqlite3* db = nullptr;
  ASSERT_EQ(sqlite3_open((dir_ / MailboxStore::kFileName).string().c_str(), &db), SQLITE_OK);
  sqlite3_stmt* stmt = nullptr;
  sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM records", -1, &stmt, nullptr);
  ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
  EXPECT_EQ(sqlite3_column_int64(stmt, 0), 1) << "the expired record is gone from disk";
  sqlite3_finalize(stmt);
  sqlite3_close(db);
  EXPECT_EQ(store.Poll("account:bob", 0, 10, 1 << 20)->records.size(), 1u);
}

// NR001's data-folder rule 2: a store from a newer build is refused and left as it is.
TEST_F(MailboxStoreTest, ANewerSchemaIsRefusedUntouched) {
  Open();
  store_.reset();
  sqlite3* db = nullptr;
  ASSERT_EQ(sqlite3_open((dir_ / MailboxStore::kFileName).string().c_str(), &db), SQLITE_OK);
  ASSERT_EQ(sqlite3_exec(db, "PRAGMA user_version=3", nullptr, nullptr, nullptr), SQLITE_OK);
  sqlite3_close(db);
  const auto opened = MailboxStore::Open(dir_.string(), {});
  ASSERT_FALSE(static_cast<bool>(opened));
  EXPECT_NE(opened.error().message.find("from a newer pp-node (schema 3, this one 2)"), std::string::npos);
  ASSERT_EQ(sqlite3_open((dir_ / MailboxStore::kFileName).string().c_str(), &db), SQLITE_OK);
  sqlite3_stmt* stmt = nullptr;
  sqlite3_prepare_v2(db, "PRAGMA user_version", -1, &stmt, nullptr);
  ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
  EXPECT_EQ(sqlite3_column_int(stmt, 0), 3);
  sqlite3_finalize(stmt);
  sqlite3_close(db);
}

#if !defined(_WIN32)
TEST_F(MailboxStoreTest, ItsFolderAndFileArePrivate) {
  Open();
  namespace fs = std::filesystem;
  EXPECT_EQ(fs::status(dir_).permissions() & fs::perms::all, fs::perms::owner_all);
  EXPECT_EQ(fs::status(dir_ / MailboxStore::kFileName).permissions() & fs::perms::all,
            fs::perms::owner_read | fs::perms::owner_write);
}
#endif

// NR007: besides each account's limits, the node's budget across every mailbox; the totals count live records only.
TEST_F(MailboxStoreTest, TheNodesBudgetCountsEveryMailbox) {
  mailbox::MailboxLimits limits;
  limits.max_total_bytes = 10;
  MailboxStore& store = Open(limits);
  const auto record = [](const uint64_t key, const size_t size) {
    MailRecord r;
    r.sender_account_id = "account:s";
    r.stream_id = "s";
    r.index_key = key;
    r.body.assign(size, 0x01);
    return r;
  };
  ASSERT_EQ(store.Put("account:a", record(1, 6))->outcome, MailboxStore::PutOutcome::Stored);
  EXPECT_EQ(store.Put("account:b", record(1, 6))->outcome, MailboxStore::PutOutcome::FullNode) << "another account's";
  EXPECT_EQ(store.Put("account:b", record(2, 4))->outcome, MailboxStore::PutOutcome::Stored);
  const auto totals = store.TotalsNow();
  ASSERT_TRUE(totals);
  EXPECT_EQ(totals->records, 2);
  EXPECT_EQ(totals->bytes, 10);
  EXPECT_EQ(totals->mailboxes, 2);
}

TEST_F(MailboxStoreTest, AProcessEndedMidPutLeavesEveryRecordWholeForTheNextStart) {
#if defined(_WIN32)
  GTEST_SKIP() << "POSIX: the child process is forked";
#else
  const mailbox::MailboxLimits roomy{.max_records = 1'000'000, .max_bytes = int64_t{1} << 30};
  Open(roomy);
  store_.reset();
  const bool killed = pp::node::testing::KilledWhileWriting(
      [&] {
        auto opened = MailboxStore::Open(dir_.string(), roomy, [this] { return now_; });
        if (!opened) {
          return;
        }
        for (uint64_t i = 1;; ++i) {
          (void)(*opened)->Put("account:bob", Record("account:alice", "s1", i, 4096));
        }
      },
      std::chrono::milliseconds(400));
  ASSERT_TRUE(killed) << "the writer ended before the kill";

  EXPECT_EQ(pp::node::testing::SqliteIntegrity((dir_ / MailboxStore::kFileName).string()), "ok");

  auto& store = Open(roomy);
  auto page = store.Poll("account:bob", 0, 1'000'000, size_t{1} << 30);
  ASSERT_TRUE(static_cast<bool>(page)) << page.error().message;
  ASSERT_FALSE(page->records.empty()) << "nothing was written before the kill";
  for (size_t i = 0; i < page->records.size(); ++i) {
    const MailRecord& r = page->records[i];
    EXPECT_EQ(r.seq, i + 1) << "a record lost or out of order";
    EXPECT_EQ(r.index_key, i + 1);
    EXPECT_EQ(r.body, std::vector<uint8_t>(4096, 0x5a)) << "record " << r.seq << " is not whole";
  }
  EXPECT_TRUE(store.Put("account:bob", Record("account:alice", "s1", page->records.size() + 1)))
      << "the next start writes on";
#endif
}
