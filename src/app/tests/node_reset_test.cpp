#include "app/NodeReset.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include <unistd.h>

namespace pp::node {
namespace {

namespace fs = std::filesystem;

void Touch(const fs::path& path, const std::string& text = "x") {
  fs::create_directories(path.parent_path());
  std::ofstream(path) << text;
}

class NodeResetTest : public ::testing::Test {
protected:
  void SetUp() override {
    root_ = fs::temp_directory_path() / ("pp-node-reset-" + std::to_string(::getpid()) + "-" +
                                         ::testing::UnitTest::GetInstance()->current_test_info()->name());
    fs::remove_all(root_);
    data_ = root_ / "data";
    fs::create_directories(data_);
    ::unsetenv(kResetEnv);
    ::unsetenv(kResetFileEnv);
  }
  void TearDown() override {
    ::unsetenv(kResetEnv);
    ::unsetenv(kResetFileEnv);
    fs::remove_all(root_);
  }
  fs::path root_;
  fs::path data_;
};

TEST_F(NodeResetTest, TheFileIsTheSettingElseInTheDataFolder) {
  EXPECT_EQ(ResetFilePath("/var/lib/pp-node"), "/var/lib/pp-node/pp-node-reset");
  ::setenv(kResetFileEnv, "/boot/firmware/pp-node-reset", 1);
  EXPECT_EQ(ResetFilePath("/var/lib/pp-node"), "/boot/firmware/pp-node-reset");
}

TEST_F(NodeResetTest, NothingAskedNothingDone) {
  EXPECT_FALSE(ResetAsked(data_.string(), (data_ / kResetFileName).string()));
}

TEST_F(NodeResetTest, TheFileMovesTheDataAndThePinAsideOnce) {
  Touch(data_ / "pp-node.lock");
  Touch(data_ / "profiles" / "default" / "identity.enc");
  Touch(data_ / "profiles.json");
  Touch(data_ / "reset-20260101T000000Z" / "old");
  const fs::path pin = root_ / "pin-state" / "pin";
  Touch(pin, "246810");
  const fs::path reset_file = root_ / "boot" / kResetFileName;
  Touch(reset_file);

  const auto why = ResetAsked(data_.string(), reset_file.string());
  ASSERT_TRUE(why);
  EXPECT_NE(why->find("reset file"), std::string::npos);
  auto aside = ResetNodeData(data_.string(), pin.string(), reset_file.string(), "pp-node.lock");
  ASSERT_TRUE(aside) << aside.error().message;

  const fs::path moved(*aside);
  EXPECT_EQ(moved.parent_path(), data_);
  EXPECT_EQ(moved.filename().string().rfind(kResetAsidePrefix, 0), 0u);
  EXPECT_TRUE(fs::exists(moved / "profiles" / "default" / "identity.enc"));
  EXPECT_TRUE(fs::exists(moved / "profiles.json"));
  EXPECT_TRUE(fs::exists(moved / "pin")) << "the kept PIN goes with the data it opens";
  EXPECT_FALSE(fs::exists(pin));
  EXPECT_TRUE(fs::exists(data_ / "pp-node.lock")) << "the lock stays";
  EXPECT_TRUE(fs::exists(data_ / "reset-20260101T000000Z" / "old")) << "earlier resets stay where they are";
  EXPECT_FALSE(fs::exists(data_ / "profiles"));
  EXPECT_FALSE(fs::exists(reset_file)) << "removed: one reset per file";
  EXPECT_FALSE(ResetAsked(data_.string(), reset_file.string()));
}

TEST_F(NodeResetTest, TheSettingResetsOncePerValue) {
  const std::string reset_file = (data_ / kResetFileName).string();
  ::setenv(kResetEnv, "1", 1);
  ASSERT_TRUE(ResetAsked(data_.string(), reset_file));
  Touch(data_ / "profiles.json");
  ASSERT_TRUE(ResetNodeData(data_.string(), (data_ / "pp-node-pin").string(), reset_file, "pp-node.lock"));
  EXPECT_FALSE(ResetAsked(data_.string(), reset_file)) << "left on: no second reset";
  ::setenv(kResetEnv, "2", 1);
  EXPECT_TRUE(ResetAsked(data_.string(), reset_file)) << "a new value resets again";
  ::unsetenv(kResetEnv);
  EXPECT_FALSE(ResetAsked(data_.string(), reset_file));
  EXPECT_FALSE(fs::exists(data_ / kResetRecordFileName)) << "unset: the record goes";
  ::setenv(kResetEnv, "1", 1);
  EXPECT_TRUE(ResetAsked(data_.string(), reset_file)) << "so the same value later resets again";
}

TEST_F(NodeResetTest, AResetFileThatCannotBeRemovedMovesNothing) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "root removes it anyway";
  }
  const fs::path boot = root_ / "boot";
  Touch(boot / kResetFileName);
  Touch(data_ / "profiles.json");
  fs::permissions(boot, fs::perms::owner_read | fs::perms::owner_exec);
  auto aside =
      ResetNodeData(data_.string(), (data_ / "pp-node-pin").string(), (boot / kResetFileName).string(), "pp-node.lock");
  fs::permissions(boot, fs::perms::owner_all);
  EXPECT_FALSE(aside);
  EXPECT_TRUE(fs::exists(data_ / "profiles.json")) << "nothing moved";
}

} // namespace
} // namespace pp::node
