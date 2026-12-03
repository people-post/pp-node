#include "node/mailbox/MailboxSettings.h"

#include <gtest/gtest.h>

#include <map>
#include <string>

#include "node/Names.h"

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

using namespace pp::node;

namespace {

struct FakeEnv {
  std::map<std::string, std::string> vars;
  mailbox::MailboxSettings::Env Lookup() const {
    return [this](const char* name) -> const char* {
      const auto it = vars.find(name);
      return it == vars.end() ? nullptr : it->second.c_str();
    };
  }
};

} // namespace

// projects/node-relay NR007: on with the defaults below; it runs only while the relay role does (off until asked).
TEST(MailboxSettingsTest, OnWithTheDefaultsWhenNothingIsWritten) {
  const auto s = mailbox::MailboxSettings::Read(nullptr, {});
  ASSERT_TRUE(static_cast<bool>(s)) << s.error().message;
  EXPECT_TRUE(s->enabled);
  EXPECT_EQ(s->retention_days, 7);
  EXPECT_EQ(s->max_records, 1000);
  EXPECT_EQ(s->max_bytes, 16 * 1024 * 1024);
  EXPECT_EQ(s->Describe(), "on, keeps 7 days, 1000 records / 16 MiB per account, 1024 MiB in all");
}

TEST(MailboxSettingsTest, TheFileSetsThemAndTheEnvironmentWins) {
  Object section;
  section.set("retention_days", int64_t{14});
  section.set("max_records", int64_t{500});
  FakeEnv env;
  env.vars["PP_NODE_MAILBOX_MAX_RECORDS"] = " 200 ";
  env.vars["PP_NODE_MAILBOX_MAX_BYTES"] = "1048576";
  const auto s = mailbox::MailboxSettings::Read(&section, env.Lookup());
  ASSERT_TRUE(static_cast<bool>(s)) << s.error().message;
  EXPECT_TRUE(s->enabled);
  EXPECT_EQ(s->retention_days, 14);
  EXPECT_EQ(s->max_records, 200);
  EXPECT_EQ(s->max_bytes, 1048576);
  EXPECT_EQ(s->Describe(), "on, keeps 14 days, 200 records / 1 MiB per account, 1024 MiB in all");

  env.vars["PP_NODE_MAILBOX_ENABLED"] = "off";
  const auto off = mailbox::MailboxSettings::Read(&section, env.Lookup());
  EXPECT_FALSE(off->enabled);
  EXPECT_EQ(off->Describe(), "off (node.mailbox.enabled)");
}

TEST(MailboxSettingsTest, AWrongValueIsAnErrorNamingItsKey) {
  Object wrong_type;
  wrong_type.set("retention_days", "seven");
  auto s = mailbox::MailboxSettings::Read(&wrong_type, {});
  ASSERT_FALSE(static_cast<bool>(s));
  EXPECT_NE(s.error().message.find("node.mailbox.retention_days"), std::string::npos);

  Object too_long;
  too_long.set("retention_days", int64_t{90});
  s = mailbox::MailboxSettings::Read(&too_long, {});
  ASSERT_FALSE(static_cast<bool>(s));
  EXPECT_NE(s.error().message.find("outside (1 to 30)"), std::string::npos);

  FakeEnv env;
  env.vars["PP_NODE_MAILBOX_MAX_BYTES"] = "lots";
  s = mailbox::MailboxSettings::Read(nullptr, env.Lookup());
  ASSERT_FALSE(static_cast<bool>(s));
  EXPECT_NE(s.error().message.find("PP_NODE_MAILBOX_MAX_BYTES"), std::string::npos);

  env.vars["PP_NODE_MAILBOX_MAX_BYTES"] = "1024";
  EXPECT_FALSE(static_cast<bool>(mailbox::MailboxSettings::Read(nullptr, env.Lookup()))) << "below one large record";

  Object not_bool;
  not_bool.set("enabled", "yes");
  EXPECT_FALSE(static_cast<bool>(mailbox::MailboxSettings::Read(&not_bool, {})));
}

TEST(MailboxSettingsTest, KeysItDoesNotKnowAreNamed) {
  Object section;
  section.set("retention_day", int64_t{30});
  std::vector<std::string> unknown;
  const auto s = mailbox::MailboxSettings::Read(&section, {}, &unknown);
  ASSERT_TRUE(static_cast<bool>(s));
  EXPECT_EQ(s->retention_days, 7) << "the typo did not set it";
  EXPECT_EQ(unknown, std::vector<std::string>{"retention_day"});
}
