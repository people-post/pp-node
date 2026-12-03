#include "node/relay/RelaySettings.h"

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
  relay::RelaySettings::Env Lookup() const {
    return [this](const char* name) -> const char* {
      const auto it = vars.find(name);
      return it == vars.end() ? nullptr : it->second.c_str();
    };
  }
};

} // namespace

// projects/node-services SV007: the relay role is off until enabled (Hongwei, 2026-11-27).
TEST(RelaySettingsTest, OffUntilEnabledAndTheEnvironmentWins) {
  const auto none = relay::RelaySettings::Read(nullptr, {});
  ASSERT_TRUE(static_cast<bool>(none)) << none.error().message;
  EXPECT_FALSE(none->enabled);
  EXPECT_EQ(none->Describe(), "off (node.relay.enabled)");

  Object section;
  section.set("enabled", true);
  EXPECT_TRUE(relay::RelaySettings::Read(&section, {})->enabled);
  EXPECT_EQ(relay::RelaySettings::Read(&section, {})->Describe(), "on");
  section.set("certificate", "/etc/pp-node/relay.cert");
  EXPECT_EQ(relay::RelaySettings::Read(&section, {})->certificate, "/etc/pp-node/relay.cert");

  FakeEnv env;
  env.vars["PP_NODE_RELAY_ENABLED"] = " off ";
  EXPECT_FALSE(relay::RelaySettings::Read(&section, env.Lookup())->enabled);
}

TEST(RelaySettingsTest, AWrongValueNamesItsKeyAndUnknownKeysAreNamed) {
  Object not_bool;
  not_bool.set("enabled", "yes");
  auto s = relay::RelaySettings::Read(&not_bool, {});
  ASSERT_FALSE(static_cast<bool>(s));
  EXPECT_NE(s.error().message.find("node.relay.enabled"), std::string::npos);

  FakeEnv env;
  env.vars["PP_NODE_RELAY_ENABLED"] = "maybe";
  s = relay::RelaySettings::Read(nullptr, env.Lookup());
  ASSERT_FALSE(static_cast<bool>(s));
  EXPECT_NE(s.error().message.find("PP_NODE_RELAY_ENABLED"), std::string::npos);

  Object section;
  section.set("retention_days", int64_t{3});
  std::vector<std::string> unknown;
  ASSERT_TRUE(static_cast<bool>(relay::RelaySettings::Read(&section, {}, &unknown)));
  EXPECT_EQ(unknown, std::vector<std::string>{"retention_days"}) << "the mailbox's key, in the wrong section";
}
