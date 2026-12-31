// The presets (docs/PRESETS.md, packaging/pp-node/presets/): each file loads as a config, holds only keys the node
// reads, says what its preset says, and passes the start's rules. A key the node does not know is ignored at start
// (logged), so a mistyped one would load silently: here it fails.

#include "app/NodeConfigLoad.h"
#include "app/NodeDhtHelpConfig.h"
#include "app/NodeOutward.h"
#include "common/Value.h"
#include "common/ValueJson.h"
#include "core/product/ConfigSectionsJson.h"
#include "core/product/DeploymentProfile.h"
#include "node/mailbox/MailboxSettings.h"
#include "node/relay/RelaySettings.h"
#include "node/store/StoreSettings.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <ostream>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

using ::pp::common::Object;
using ::pp::common::Value;

constexpr int64_t kMiB = int64_t{1} << 20;
constexpr int64_t kGiB = int64_t{1} << 30;

#if defined(_WIN32)
void UnsetEnv(const char* name) {
  _putenv_s(name, "");
}
#else
void UnsetEnv(const char* name) {
  unsetenv(name);
}
#endif

std::string PresetPath(const std::string& name) {
  return std::string(PP_NODE_PRESETS_DIR) + "/" + name + ".json";
}

Object ReadPreset(const std::string& name) {
  std::ifstream in(PresetPath(name));
  std::stringstream text;
  text << in.rdbuf();
  auto parsed = ::pp::common::TryParseObject(text.str());
  EXPECT_TRUE(parsed.has_value()) << PresetPath(name) << " is not a JSON object";
  return parsed.value_or(Object{});
}

pp::node::Roe<pp::node::NodeConfig> LoadPreset(const std::string& name) {
  UnsetEnv("PP_CONFIG");
  UnsetEnv("PP_BROWSER_CONFIG");
  ::pp::core::ResetActiveBackendForTest();
  std::vector<std::string> owned{"pp-node", "--config", PresetPath(name)};
  std::vector<char*> argv;
  for (auto& s : owned) {
    argv.push_back(s.data());
  }
  argv.push_back(nullptr);
  return pp::node::LoadNodeConfig(static_cast<int>(owned.size()), argv.data());
}

/** The keys of `file` that `known` has not, as dotted paths under `at`; objects in both recurse. */
void UnknownKeys(const Object& file, const Object& known, const std::string& at, std::vector<std::string>& out) {
  for (const auto& [key, value] : file.fields()) {
    const std::string path = at.empty() ? key : at + "." + key;
    if (!known.contains(key)) {
      out.push_back(path);
      continue;
    }
    const Object* inner = ::pp::common::asObject(value);
    const Object* known_inner = known.getObject(key);
    if (inner != nullptr && known_inner != nullptr) {
      UnknownKeys(*inner, *known_inner, path, out);
    }
  }
}

/** An object naming each of `keys` (the values are not read). */
Object Keys(std::initializer_list<const char*> keys) {
  Object out;
  for (const char* key : keys) {
    out.set(key, Value(true));
  }
  return out;
}

/**
 * Every key the node reads of a config file, as the readers have them: the top level (LoadNodeConfig), the `mesh`
 * section as core writes a whole one (MeshConfigToObject) and the node's own `media_relay_strangers`, and in `node`
 * the keys ReadNodeOutwardAsk and ReadNodeDhtHelpConfig read. The service sections' keys are their readers' own
 * (`unknown` below), so they are not listed here.
 */
Object KnownKeys() {
  Object mesh = ::pp::core::MeshConfigToObject(pp::node::NodeConfig{}.mesh);
  mesh.set("media_relay_strangers", Value(true));
  Object dht = Keys({"help"});
  dht.set("help_limits", Keys({"in_flight", "per_minute", "strangers_in_flight", "strangers_per_minute",
                               "network_in_flight", "asker_in_flight", "asker_per_minute"}));
  Object node = Keys({"helpers", "listed", "relay", "mailbox", "store"});
  node.set("dht", dht);
  Object root = Keys({"config_version", "data_dir", "backend", "registration", "relay"});
  root.set("mesh", mesh);
  root.set("node", node);
  return root;
}

/** What one preset says (docs/PRESETS.md). */
struct Expected {
  const char* name;
  bool listed;
  bool dht;
  bool circuit_relay;
  pp::mesh::RelayStrangers strangers;
  int64_t grace_days;
};

/** A preset by its name in test listings (gtest would print the struct's bytes). */
void PrintTo(const Expected& preset, std::ostream* out) {
  *out << preset.name;
}

class NodePresetTest : public ::testing::TestWithParam<Expected> {};

TEST_P(NodePresetTest, TheFileHoldsOnlyKeysTheNodeReads) {
  const Expected& want = GetParam();
  const Object file = ReadPreset(want.name);
  std::vector<std::string> unknown;
  UnknownKeys(file, KnownKeys(), "", unknown);
  const Object* node = file.getObject("node");
  ASSERT_NE(node, nullptr);
  const pp::node::relay::SettingsEnv no_env = [](const char*) -> const char* { return nullptr; };
  std::vector<std::string> service_unknown;
  ASSERT_TRUE(pp::node::relay::RelaySettings::Read(node->getObject("relay"), no_env, &service_unknown));
  for (const auto& key : service_unknown) {
    unknown.push_back("node.relay." + key);
  }
  service_unknown.clear();
  ASSERT_TRUE(pp::node::mailbox::MailboxSettings::Read(node->getObject("mailbox"), no_env, &service_unknown));
  for (const auto& key : service_unknown) {
    unknown.push_back("node.mailbox." + key);
  }
  service_unknown.clear();
  ASSERT_TRUE(pp::node::store::StoreSettings::Read(node->getObject("store"), no_env, &service_unknown));
  for (const auto& key : service_unknown) {
    unknown.push_back("node.store." + key);
  }
  EXPECT_TRUE(unknown.empty()) << "keys the node does not read: " << ::testing::PrintToString(unknown);
}

TEST_P(NodePresetTest, TheFileLoadsAsThePresetSays) {
  const Expected& want = GetParam();
  auto config = LoadPreset(want.name);
  ASSERT_TRUE(config) << config.error().message;

  EXPECT_EQ(config->mesh.capabilities.circuit_relay, want.circuit_relay);
  EXPECT_TRUE(config->mesh.capabilities.media_relay);
  EXPECT_EQ(config->mesh.capabilities.dht, want.dht);
  EXPECT_FALSE(config->mesh.capabilities.ledger_gateway);
  EXPECT_EQ(config->media_relay_strangers, want.strangers);
  EXPECT_EQ(config->mesh.pricing.media_relay.mode, "volunteer");
  EXPECT_EQ(config->mesh.pricing.media_relay.rate, 0.0);

  const pp::node::relay::SettingsEnv no_env = [](const char*) -> const char* { return nullptr; };
  auto relay = pp::node::relay::RelaySettings::Read(config->node.getObject("relay"), no_env);
  ASSERT_TRUE(relay) << relay.error().message;
  EXPECT_TRUE(relay->enabled);
  EXPECT_EQ(relay->grace_days, want.grace_days);
  auto mailbox = pp::node::mailbox::MailboxSettings::Read(config->node.getObject("mailbox"), no_env);
  ASSERT_TRUE(mailbox) << mailbox.error().message;
  EXPECT_TRUE(mailbox->enabled);
  auto store = pp::node::store::StoreSettings::Read(config->node.getObject("store"), no_env);
  ASSERT_TRUE(store) << store.error().message;
  EXPECT_TRUE(store->enabled);
  EXPECT_EQ(store->quota_bytes, 256 * kMiB);
  EXPECT_EQ(store->read_bytes_per_day, 4 * kGiB);
  EXPECT_EQ(store->anyone_by, pp::node::store::AnyoneBy::kNobody);
}

// The space for members is the parent's to set (it knows the disk): a preset alone leaves the node's own bounds.
TEST_P(NodePresetTest, APresetAloneKeepsTheNodesOwnBounds) {
  const Expected& want = GetParam();
  const Object file = ReadPreset(want.name);
  const Object* store_section = file.getObject("node") ? file.getObject("node")->getObject("store") : nullptr;
  ASSERT_NE(store_section, nullptr);
  EXPECT_FALSE(store_section->contains("max_total_bytes")) << "left to the parent";
  const Object* mailbox_section = file.getObject("node")->getObject("mailbox");
  ASSERT_NE(mailbox_section, nullptr);
  EXPECT_FALSE(mailbox_section->contains("max_total_bytes")) << "the node's own bound";
  auto config = LoadPreset(want.name);
  ASSERT_TRUE(config) << config.error().message;
  const pp::node::relay::SettingsEnv no_env = [](const char*) -> const char* { return nullptr; };
  auto store = pp::node::store::StoreSettings::Read(config->node.getObject("store"), no_env);
  ASSERT_TRUE(store) << store.error().message;
  EXPECT_EQ(store->max_total_bytes, 2 * kGiB);
  EXPECT_EQ(store->disk_reserve_bytes, 1 * kGiB);
  auto mailbox = pp::node::mailbox::MailboxSettings::Read(config->node.getObject("mailbox"), no_env);
  ASSERT_TRUE(mailbox) << mailbox.error().message;
  EXPECT_EQ(mailbox->max_total_bytes, 1 * kGiB);
}

// The start's rules on what the file asks: not listed means no DHT; helping follows taking part.
TEST_P(NodePresetTest, TheStartTakesWhatTheFileAsks) {
  const Expected& want = GetParam();
  auto config = LoadPreset(want.name);
  ASSERT_TRUE(config) << config.error().message;
  auto ask = pp::node::ReadNodeOutwardAsk(config->node, nullptr, nullptr);
  ASSERT_TRUE(ask) << ask.error().message;
  ASSERT_TRUE(ask->listed.has_value());
  EXPECT_EQ(*ask->listed, want.listed);
  EXPECT_FALSE(ask->helpers.has_value()) << "the build's helpers";
  std::vector<std::string> warnings;
  auto outward = pp::node::ApplyNodeOutward(*ask, config->mesh, false, warnings);
  ASSERT_TRUE(outward) << outward.error().message;
  EXPECT_EQ(outward->listed, want.listed);

  auto help = pp::node::ReadNodeDhtHelpConfig(
      config->node, [](const char*) -> const char* { return nullptr; }, config->mesh.capabilities.dht);
  ASSERT_TRUE(help) << help.error().message;
  EXPECT_EQ(help->help, want.dht);
  EXPECT_EQ(pp::node::NodeDhtHelpLimitsProblem(help->limits), "") << "the mesh's starting limits";
}

INSTANTIATE_TEST_SUITE_P(
    Presets, NodePresetTest,
    ::testing::Values(Expected{"friends", false, false, false, pp::mesh::RelayStrangers::Never, 30},
                      Expected{"friends-for-a-while", false, false, false, pp::mesh::RelayStrangers::Never, 1},
                      Expected{"help-the-network", true, true, true, pp::mesh::RelayStrangers::Always, 30}),
    [](const ::testing::TestParamInfo<Expected>& info) {
      std::string name;
      for (const char* c = info.param.name; *c; ++c) {
        name += *c == '-' ? '_' : *c;
      }
      return name;
    });

// The key check itself: a mistyped key, at any depth, is named.
TEST(NodePresetKeysTest, AKeyTheNodeDoesNotReadIsNamed) {
  auto file = ::pp::common::TryParseObject(
      R"({"config_version":1,"mesh":{"capabilities":{"dht":false,"circuit":true},"media_relay_stranger":"never"},)"
      R"("node":{"listed":false,"dht":{"helps":true},"relays":{}}})");
  ASSERT_TRUE(file.has_value());
  std::vector<std::string> unknown;
  UnknownKeys(*file, KnownKeys(), "", unknown);
  const std::set<std::string> got(unknown.begin(), unknown.end());
  EXPECT_EQ(got, (std::set<std::string>{"mesh.capabilities.circuit", "mesh.media_relay_stranger", "node.dht.helps",
                                        "node.relays"}));
}

} // namespace
