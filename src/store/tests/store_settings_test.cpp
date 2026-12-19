#include "node/store/StoreSettings.h"

#include <gtest/gtest.h>

#include <map>
#include <string>
#include <vector>

#include "node/Names.h"

namespace pp::core {}
namespace core = ::pp::core;
using namespace ::pp::core;

using namespace pp::node;
using store::AnyoneBy;
using store::StoreSettings;

namespace {

struct FakeEnv {
  std::map<std::string, std::string> vars;
  StoreSettings::Env Lookup() const {
    return [this](const char* name) -> const char* {
      const auto it = vars.find(name);
      return it == vars.end() ? nullptr : it->second.c_str();
    };
  }
};

} // namespace

// projects/store DESIGN § 6: on by default, with bounds an owner can't get wrong quietly.
TEST(StoreSettingsTest, OnByDefaultWithTheDesignsDefaults) {
  const auto s = StoreSettings::Read(nullptr, {});
  ASSERT_TRUE(static_cast<bool>(s)) << s.error().message;
  EXPECT_TRUE(s->enabled);
  EXPECT_EQ(s->quota_bytes, 256 * StoreSettings::kMiB);
  EXPECT_EQ(s->max_total_bytes, 2 * StoreSettings::kGiB);
  EXPECT_EQ(s->disk_reserve_bytes, StoreSettings::kGiB);
  EXPECT_EQ(s->max_hold_days, 0);
  EXPECT_EQ(s->anyone_by, AnyoneBy::kNobody);
  EXPECT_EQ(s->scrub_days, 30);

  const auto limits = s->Limits(7 * 24 * 3600);
  EXPECT_EQ(limits.quota_bytes, static_cast<uint64_t>(s->quota_bytes));
  EXPECT_EQ(limits.max_total_bytes, static_cast<uint64_t>(s->max_total_bytes));
  EXPECT_EQ(limits.max_hold_s, 0);
  EXPECT_EQ(limits.pending_s, 24 * 3600);
  EXPECT_EQ(limits.grace_s, 7 * 24 * 3600) << "the relay's grace";
  EXPECT_EQ(limits.public_peer_read_bytes_per_day, static_cast<uint64_t>(256 * StoreSettings::kMiB));
}

TEST(StoreSettingsTest, TheFileThenTheEnvironment) {
  Object section;
  section.set("quota_bytes", int64_t{64} * StoreSettings::kMiB);
  section.set("max_hold_days", int64_t{365});
  section.set("anyone_by", "owner");
  auto s = StoreSettings::Read(&section, {});
  ASSERT_TRUE(static_cast<bool>(s)) << s.error().message;
  EXPECT_EQ(s->quota_bytes, 64 * StoreSettings::kMiB);
  EXPECT_EQ(s->Limits(0).max_hold_s, 365LL * 24 * 3600);
  EXPECT_EQ(s->anyone_by, AnyoneBy::kOwner);

  FakeEnv env;
  env.vars["PP_NODE_STORE_ENABLED"] = "off";
  env.vars["PP_NODE_STORE_ANYONE_BY"] = "accounts";
  env.vars["PP_NODE_STORE_QUOTA_BYTES"] = "2097152";
  s = StoreSettings::Read(&section, env.Lookup());
  ASSERT_TRUE(static_cast<bool>(s)) << s.error().message;
  EXPECT_FALSE(s->enabled);
  EXPECT_EQ(s->anyone_by, AnyoneBy::kAccounts);
  EXPECT_EQ(s->quota_bytes, 2 * StoreSettings::kMiB);
  EXPECT_EQ(s->Describe(), "off (node.store.enabled)");
}

TEST(StoreSettingsTest, AValueOutsideItsBoundsNamesItsKeyAndUnknownKeysAreNamed) {
  const std::vector<std::pair<const char*, int64_t>> outside = {{"quota_bytes", StoreSettings::kMiB - 1},
                                                                {"max_total_bytes", 16 * StoreSettings::kMiB - 1},
                                                                {"max_hold_days", 36501},
                                                                {"max_pending", 0},
                                                                {"pending_hours", 169},
                                                                {"scrub_days", 0},
                                                                {"scrub_bytes_per_s", 1024}};
  for (const auto& [key, value] : outside) {
    Object section;
    section.set(key, value);
    const auto s = StoreSettings::Read(&section, {});
    ASSERT_FALSE(static_cast<bool>(s)) << key;
    EXPECT_NE(s.error().message.find(std::string("node.store.") + key), std::string::npos) << s.error().message;
  }

  Object section;
  section.set("anyone_by", "everyone");
  auto s = StoreSettings::Read(&section, {});
  ASSERT_FALSE(static_cast<bool>(s));
  EXPECT_NE(s.error().message.find("node.store.anyone_by"), std::string::npos);

  Object typo;
  typo.set("quota_byte", int64_t{1});
  std::vector<std::string> unknown;
  s = StoreSettings::Read(&typo, {}, &unknown);
  ASSERT_TRUE(static_cast<bool>(s));
  ASSERT_EQ(unknown.size(), 1u);
  EXPECT_EQ(unknown[0], "quota_byte");
}
