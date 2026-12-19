#include "node/store/StoreOperatorCommand.h"

#include "node/store/StoreDb.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

#include "node/Names.h"

namespace pp::core {}
namespace core = ::pp::core;
using namespace ::pp::core;

using namespace pp::node;
using store::HoldAsk;
using store::HoldRefusal;
using store::StoreDb;

namespace {

constexpr int64_t kDay = 24LL * 3600 * 1000;

BlobId IdOf(uint8_t seed) {
  std::vector<uint8_t> bytes(seed, 0x33);
  return BlobId::Of(bytes);
}

class StoreOperatorCommandTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("pp-store-op-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }

  std::unique_ptr<StoreDb> Open() {
    StoreDb::Options options;
    options.clock = [this] { return now_; };
    options.disk_free = []() -> std::optional<uint64_t> { return uint64_t{1} << 40; };
    auto opened = StoreDb::Open(dir_.string(), std::move(options));
    EXPECT_TRUE(static_cast<bool>(opened)) << (opened ? "" : opened.error().message);
    return opened ? std::move(*opened) : nullptr;
  }

  /** alice keeps a blob for accounts, until a day from now; the owner keeps a public one, until released. */
  void Fill() {
    auto db = Open();
    ASSERT_TRUE(db);
    HoldAsk ask;
    ask.account_id = "alice";
    ask.blob_id = IdOf(1);
    ask.byte_length = 10;
    ask.until = now_ + kDay;
    auto held = db->Hold(ask);
    ASSERT_TRUE(held && held->refusal == HoldRefusal::kNone);
    ask.account_id = "owner";
    ask.blob_id = IdOf(2);
    ask.byte_length = 20;
    ask.until = 0;
    ask.read = StoreRead::kAnyone;
    ask.anyone_allowed = true;
    held = db->Hold(ask);
    ASSERT_TRUE(held && held->refusal == HoldRefusal::kNone);
    ASSERT_TRUE(db->ChunkLanded(IdOf(2), 0));
    ASSERT_TRUE(*db->Report(IdOf(2), "QmPeer", "not theirs to share"));
  }

  int Run(const std::vector<std::string>& args) {
    out_.str({});
    err_.str({});
    return store::RunStoreOperatorCommand(args, dir_.string(), [this] { return now_; }, out_, err_);
  }

  std::filesystem::path dir_;
  int64_t now_ = 1'764'201'600'000;
  std::ostringstream out_;
  std::ostringstream err_;
};

} // namespace

TEST_F(StoreOperatorCommandTest, WithNoStoreItSaysSoAndChangesNothing) {
  EXPECT_EQ(Run({}), 0);
  EXPECT_NE(out_.str().find("no store kept"), std::string::npos) << out_.str();
  EXPECT_EQ(Run({"purge", "alice"}), 1);
  EXPECT_FALSE(std::filesystem::exists(dir_)) << "nothing made";
  EXPECT_EQ(Run({"frobnicate"}), 2);
  EXPECT_EQ(Run({"accounts", "--account"}), 2);
}

TEST_F(StoreOperatorCommandTest, TheSummaryAccountsAndReports) {
  Fill();
  ASSERT_EQ(Run({}), 0) << err_.str();
  EXPECT_NE(out_.str().find("2 blob(s)"), std::string::npos) << out_.str();
  EXPECT_NE(out_.str().find("1 complete, 1 pending"), std::string::npos) << out_.str();
  EXPECT_NE(out_.str().find("2 hold(s): 1 with an end, 1 public"), std::string::npos) << out_.str();
  EXPECT_NE(out_.str().find("1 report(s) waiting"), std::string::npos) << out_.str();

  ASSERT_EQ(Run({"accounts"}), 0) << err_.str();
  EXPECT_NE(out_.str().find("alice: 1 hold(s)"), std::string::npos) << out_.str();
  EXPECT_NE(out_.str().find("owner: 1 hold(s)"), std::string::npos) << out_.str();
  ASSERT_EQ(Run({"accounts", "--account", "owner"}), 0) << err_.str();
  EXPECT_NE(out_.str().find(IdOf(2).ToString()), std::string::npos) << out_.str();
  EXPECT_NE(out_.str().find("public, until released"), std::string::npos) << out_.str();
  ASSERT_EQ(Run({"accounts", "--account", "carol"}), 0);
  EXPECT_NE(out_.str().find("no holds"), std::string::npos);

  ASSERT_EQ(Run({"reports"}), 0) << err_.str();
  EXPECT_NE(out_.str().find("from QmPeer: not theirs to share"), std::string::npos) << out_.str();
  ASSERT_EQ(Run({"dismiss", IdOf(2).ToString()}), 0) << err_.str();
  ASSERT_EQ(Run({"reports"}), 0);
  EXPECT_NE(out_.str().find("no reports"), std::string::npos) << out_.str();
  EXPECT_EQ(Run({"dismiss", "not-an-id"}), 2);
}

TEST_F(StoreOperatorCommandTest, WithholdDeleteAndPurge) {
  Fill();
  ASSERT_EQ(Run({"withhold", IdOf(2).ToString()}), 0) << err_.str();
  {
    auto db = Open();
    EXPECT_TRUE(*db->IsWithheld(IdOf(2)));
    EXPECT_TRUE(*db->Blob(IdOf(2))) << "kept without --delete";
  }
  ASSERT_EQ(Run({"unwithhold", IdOf(2).ToString()}), 0) << err_.str();
  ASSERT_EQ(Run({"withhold", IdOf(2).ToString(), "--delete"}), 0) << err_.str();
  EXPECT_NE(out_.str().find("ended 1 hold(s)"), std::string::npos) << out_.str();
  {
    auto db = Open();
    EXPECT_TRUE(*db->IsWithheld(IdOf(2))) << "the mark stays";
    EXPECT_FALSE(*db->Blob(IdOf(2))) << "its bytes went";
  }

  ASSERT_EQ(Run({"purge", "alice"}), 0) << err_.str();
  EXPECT_NE(out_.str().find("ended 1 hold(s) of alice"), std::string::npos) << out_.str();
  auto db = Open();
  EXPECT_EQ(db->Totals()->holds, 0u);
}
