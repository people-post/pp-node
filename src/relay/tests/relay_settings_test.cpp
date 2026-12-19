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

// projects/relay-payment RP003: a ledger node and its genesis stand for a network card, set together.
TEST(RelaySettingsTest, PaymentSettingsAreCheckedAndGoTogether) {
  const auto none = relay::RelaySettings::Read(nullptr, {});
  ASSERT_TRUE(static_cast<bool>(none));
  EXPECT_TRUE(none->payment_ledger.empty());
  EXPECT_TRUE(none->payment_networks.empty());
  EXPECT_EQ(none->payment_quote_hours, 24);

  const std::string node = "/dns4/ledger.example.org/udp/8519/adp/2/p2p/12D3KooWExample";
  const std::string genesis(64, 'a');
  FakeEnv env;
  env.vars["PP_NODE_RELAY_PAYMENT_LEDGER"] = node;
  auto s = relay::RelaySettings::Read(nullptr, env.Lookup());
  ASSERT_FALSE(static_cast<bool>(s)) << "a node without its genesis";
  EXPECT_NE(s.error().message.find("go together"), std::string::npos);

  env.vars["PP_NODE_RELAY_PAYMENT_GENESIS"] = genesis;
  EXPECT_FALSE(static_cast<bool>(relay::RelaySettings::Read(nullptr, env.Lookup()))) << "no network id";
  env.vars["PP_NODE_RELAY_PAYMENT_NETWORK"] = "pp-test-net";
  s = relay::RelaySettings::Read(nullptr, env.Lookup());
  ASSERT_TRUE(static_cast<bool>(s)) << s.error().message;
  EXPECT_EQ(s->payment_network, "pp-test-net");
  EXPECT_EQ(s->payment_ledger, node);
  EXPECT_EQ(s->payment_genesis, genesis);

  env.vars["PP_NODE_RELAY_PAYMENT_GENESIS"] = genesis.substr(1);
  EXPECT_FALSE(static_cast<bool>(relay::RelaySettings::Read(nullptr, env.Lookup())));
  env.vars["PP_NODE_RELAY_PAYMENT_GENESIS"] = genesis;
  env.vars["PP_NODE_RELAY_PAYMENT_LEDGER"] = "/dns4/ledger.example.org/udp/8519/adp/2";
  EXPECT_FALSE(static_cast<bool>(relay::RelaySettings::Read(nullptr, env.Lookup()))) << "no PeerId";

  Object section;
  section.set("payment_quote_hours", int64_t{169});
  EXPECT_FALSE(static_cast<bool>(relay::RelaySettings::Read(&section, {})));
  section.set("payment_quote_hours", int64_t{1});
  section.set("payment_networks", "/var/lib/pp-node/networks");
  std::vector<std::string> unknown;
  s = relay::RelaySettings::Read(&section, {}, &unknown);
  ASSERT_TRUE(static_cast<bool>(s));
  EXPECT_EQ(s->payment_quote_hours, 1);
  EXPECT_EQ(s->payment_networks, "/var/lib/pp-node/networks");
  EXPECT_TRUE(unknown.empty());
}

// projects/store DESIGN § 9: one grace for the relay, and the shortest end notice.
TEST(RelaySettingsTest, TheGraceIsZeroToAYear) {
  EXPECT_EQ(relay::RelaySettings::Read(nullptr, {})->grace_days, 30);
  Object section;
  section.set("grace_days", int64_t{366});
  EXPECT_FALSE(static_cast<bool>(relay::RelaySettings::Read(&section, {})));
  section.set("grace_days", int64_t{0});
  std::vector<std::string> unknown;
  const auto s = relay::RelaySettings::Read(&section, {}, &unknown);
  ASSERT_TRUE(static_cast<bool>(s));
  EXPECT_EQ(s->grace_days, 0);
  EXPECT_TRUE(unknown.empty());
  FakeEnv env;
  env.vars["PP_NODE_RELAY_GRACE_DAYS"] = "90";
  EXPECT_EQ(relay::RelaySettings::Read(nullptr, env.Lookup())->grace_days, 90);
}
