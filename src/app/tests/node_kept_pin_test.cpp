#include "app/NodeKeptPin.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <sys/stat.h>
#include <unistd.h>

#include "../../testing/KilledWhileWriting.h"

namespace pp::node {
namespace {

class NodeKeptPinTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() / ("pp-node-kept-pin-" + std::to_string(::getpid()) + "-" +
                                                     ::testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
    ::unsetenv(kKeptPinFileEnv);
  }
  void TearDown() override {
    ::unsetenv(kKeptPinFileEnv);
    std::filesystem::remove_all(dir_);
  }
  static unsigned Mode(const std::filesystem::path& p) {
    struct stat st{};
    EXPECT_EQ(::stat(p.c_str(), &st), 0) << p;
    return st.st_mode & 0777;
  }
  std::filesystem::path dir_;
};

TEST_F(NodeKeptPinTest, ThePathIsTheSettingElseInTheDataFolder) {
  EXPECT_EQ(KeptPinPath("/var/lib/pp-node"), "/var/lib/pp-node/pp-node-pin");
  ::setenv(kKeptPinFileEnv, "/var/lib/pp-node-pin/pin", 1);
  EXPECT_EQ(KeptPinPath("/var/lib/pp-node"), "/var/lib/pp-node-pin/pin");
}

TEST_F(NodeKeptPinTest, NoFileIsNoPin) {
  auto read = ReadKeptPin((dir_ / "absent").string());
  ASSERT_TRUE(read) << read.error().message;
  EXPECT_FALSE(read->has_value());
}

TEST_F(NodeKeptPinTest, KeptIsReadBackOwnerOnly) {
  const auto path = dir_ / "pin-folder" / "pin";
  ASSERT_TRUE(KeepPin(path.string(), SecretText("123456")));
  EXPECT_EQ(Mode(path), 0600u);
  EXPECT_EQ(Mode(path.parent_path()), 0700u) << "a folder it makes is the owner's alone";
  auto read = ReadKeptPin(path.string());
  ASSERT_TRUE(read) << read.error().message;
  ASSERT_TRUE(read->has_value());
  EXPECT_EQ((*read)->Reveal(), "123456");
  EXPECT_FALSE(std::filesystem::exists(path.string() + ".new")) << "nothing left beside it";
}

TEST_F(NodeKeptPinTest, KeepingAgainReplacesIt) {
  const auto path = dir_ / "pin";
  ASSERT_TRUE(KeepPin(path.string(), SecretText("111111")));
  ASSERT_TRUE(KeepPin(path.string(), SecretText("222222")));
  auto read = ReadKeptPin(path.string());
  ASSERT_TRUE(read && read->has_value());
  EXPECT_EQ((*read)->Reveal(), "222222");
}

TEST_F(NodeKeptPinTest, AProcessEndedMidKeepLeavesTheOldPinOrTheNewWhole) {
  const auto path = dir_ / "pin";
  // Ended before its rename, a keep leaves a part of its temporary file: the next start reads no PIN, or the old one.
  std::ofstream(path.string() + ".new") << "12";
  auto none = ReadKeptPin(path.string());
  ASSERT_TRUE(none) << none.error().message;
  EXPECT_FALSE(none->has_value()) << "a temporary file is not the PIN";
  ASSERT_TRUE(KeepPin(path.string(), SecretText("111111"))) << "a keep goes on past what an earlier one left";
  std::ofstream(path.string() + ".new") << "22";
  auto old = ReadKeptPin(path.string());
  ASSERT_TRUE(old && old->has_value());
  EXPECT_EQ((*old)->Reveal(), "111111");

  // Ended at any moment of its keeps, the PIN read next is one of them, whole.
#if defined(_WIN32)
  GTEST_SKIP() << "POSIX: the child process is forked";
#else
  const bool killed = pp::node::testing::KilledWhileWriting(
      [&] {
        for (int i = 0;; ++i) {
          (void)KeepPin(path.string(), SecretText(i % 2 == 0 ? "222222" : "333333"));
        }
      },
      std::chrono::milliseconds(300));
  ASSERT_TRUE(killed) << "the writer ended before the kill";
  auto read = ReadKeptPin(path.string());
  ASSERT_TRUE(read) << read.error().message;
  ASSERT_TRUE(read->has_value());
  EXPECT_TRUE((*read)->Reveal() == "222222" || (*read)->Reveal() == "333333") << "not whole: " << (*read)->Reveal();
  ASSERT_TRUE(KeepPin(path.string(), SecretText("444444")));
  EXPECT_FALSE(std::filesystem::exists(path.string() + ".new")) << "nothing left beside it";
#endif
}

TEST_F(NodeKeptPinTest, ATrailingNewlineIsNotPartOfIt) {
  const auto path = dir_ / "pin";
  {
    std::ofstream out(path);
    out << "654321\n";
  }
  ::chmod(path.c_str(), 0600);
  auto read = ReadKeptPin(path.string());
  ASSERT_TRUE(read && read->has_value());
  EXPECT_EQ((*read)->Reveal(), "654321");
}

TEST_F(NodeKeptPinTest, OneOthersCanReadOrAnEmptyOneIsRefused) {
  const auto path = dir_ / "pin";
  {
    std::ofstream out(path);
    out << "654321";
  }
  ::chmod(path.c_str(), 0644);
  EXPECT_FALSE(ReadKeptPin(path.string())) << "a PIN others can read is not used";
  {
    std::ofstream out(path, std::ios::trunc);
  }
  ::chmod(path.c_str(), 0600);
  EXPECT_FALSE(ReadKeptPin(path.string())) << "empty";
  EXPECT_FALSE(KeepPin(path.string(), SecretText(""))) << "an empty PIN is not kept";
}

TEST_F(NodeKeptPinTest, InsideTheDataFolderOrNot) {
  EXPECT_TRUE(KeptPinInsideDataDir("/var/lib/pp-node/pp-node-pin", "/var/lib/pp-node"));
  EXPECT_TRUE(KeptPinInsideDataDir("/var/lib/pp-node/pp-node-pin", "/var/lib/pp-node/"));
  EXPECT_FALSE(KeptPinInsideDataDir("/var/lib/pp-node-pin/pin", "/var/lib/pp-node")) << "a sibling, not inside";
  EXPECT_FALSE(KeptPinInsideDataDir("/var/lib/pp-node", "/var/lib/pp-node")) << "the folder itself is no file in it";
}

} // namespace
} // namespace pp::node
