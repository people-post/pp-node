#include "app/NodeConfigLoad.h"
#include "common/ValueJson.h"
#include "core/product/ConfigSectionsJson.h"
#include "core/product/DeploymentProfile.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

namespace {

#if defined(_WIN32)
void SetEnv(const char* name, const char* value) {
  _putenv_s(name, value);
}
void UnsetEnv(const char* name) {
  _putenv_s(name, "");
}
#else
void SetEnv(const char* name, const char* value) {
  setenv(name, value, 1);
}
void UnsetEnv(const char* name) {
  unsetenv(name);
}
#endif

struct EnvGuard {
  std::string name;
  explicit EnvGuard(const char* n) : name(n) { UnsetEnv(name.c_str()); }
  ~EnvGuard() { UnsetEnv(name.c_str()); }
};

std::filesystem::path WriteConfig(const std::string& json) {
  static int n = 0;
  const auto path = std::filesystem::temp_directory_path() /
                    ("pp-node-config-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                     "-" + std::to_string(++n) + ".json");
  std::ofstream(path) << json;
  return path;
}

/** argv naming `path` (empty: none). */
struct Args {
  std::vector<std::string> owned;
  std::vector<char*> argv;
  explicit Args(const std::string& path) {
    owned = path.empty() ? std::vector<std::string>{"pp-node"} : std::vector<std::string>{"pp-node", "--config", path};
    for (auto& s : owned) {
      argv.push_back(s.data());
    }
    argv.push_back(nullptr);
  }
  int argc() const { return static_cast<int>(owned.size()); }
  char** data() { return argv.data(); }
};

pp::node::Roe<pp::node::NodeConfig> Load(const std::filesystem::path& path) {
  Args args(path.string());
  return pp::node::LoadNodeConfig(args.argc(), args.data());
}

} // namespace

TEST(NodeConfigTest, TheNodeReadsItsKeysOfTheFile) {
  EnvGuard config("PP_CONFIG");
  EnvGuard old_config("PP_BROWSER_CONFIG");
  pp::node::ResetActiveBackendForTest();
  const auto path = WriteConfig(R"({
    "config_version": 1,
    "theme": "themes/dark.rcss",
    "llm": { "model": "some-model" },
    "data_dir": "/var/lib/pp-node",
    "relay": { "content_sha256": true },
    "mesh": { "amp_udp_port": 443, "mesh_publish": true, "advertise_multiaddrs": ["/ip4/203.0.113.5/udp/443/adp/2"],
              "capabilities": { "circuit_relay": true, "media_relay": false, "dht": true } },
    "node": { "relay": { "enabled": true, "retention_days": 3 } }
  })");
  auto loaded = Load(path);
  std::filesystem::remove(path);
  pp::node::ResetActiveBackendForTest();
  ASSERT_TRUE(static_cast<bool>(loaded)) << loaded.error().message;
  const pp::node::NodeConfig& c = *loaded;
  EXPECT_EQ(c.data_dir, "/var/lib/pp-node");
  EXPECT_TRUE(c.relay_content_sha256);
  EXPECT_EQ(c.mesh.amp_udp_port, 443);
  EXPECT_TRUE(c.mesh.mesh_publish);
  ASSERT_EQ(c.mesh.advertise_multiaddrs.size(), 1u);
  EXPECT_TRUE(c.mesh.capabilities.circuit_relay);
  EXPECT_FALSE(c.mesh.capabilities.media_relay);
  EXPECT_TRUE(c.mesh.capabilities.dht);
  const pp::node::Object* relay = c.node.getObject("relay");
  ASSERT_NE(relay, nullptr);
  EXPECT_EQ(relay->getIf<int64_t>("retention_days"), 3);
}

// The unanswered-send window from the file (pp-cpp-core v6.4.0's mesh.limits.unanswered_send_window_ms): a count of
// milliseconds, 0 turning it off; absent, unset (the role's preset, 15 s).
TEST(NodeConfigTest, TheFileSetsTheUnansweredSendWindow) {
  EnvGuard config("PP_CONFIG");
  EnvGuard old_config("PP_BROWSER_CONFIG");
  const auto load = [](const std::string& json) {
    pp::node::ResetActiveBackendForTest();
    const auto path = WriteConfig(json);
    auto loaded = Load(path);
    std::filesystem::remove(path);
    pp::node::ResetActiveBackendForTest();
    return loaded;
  };
  auto set = load(R"({ "mesh": { "limits": { "unanswered_send_window_ms": 30000 } } })");
  ASSERT_TRUE(static_cast<bool>(set)) << set.error().message;
  EXPECT_EQ(set->mesh.limits.unanswered_send_window, std::optional<std::chrono::milliseconds>(30000));
  auto off = load(R"({ "mesh": { "limits": { "unanswered_send_window_ms": 0 } } })");
  ASSERT_TRUE(static_cast<bool>(off)) << off.error().message;
  EXPECT_EQ(off->mesh.limits.unanswered_send_window, std::optional<std::chrono::milliseconds>(0)) << "0: off";
  auto absent = load(R"({ "mesh": { "limits": { "max_links": 100 } } })");
  ASSERT_TRUE(static_cast<bool>(absent)) << absent.error().message;
  EXPECT_FALSE(absent->mesh.limits.unanswered_send_window.has_value()) << "absent: the preset";
}

// `mesh.media_relay_strangers`: pp-node's own key in the shared `mesh` section, `always` when absent; `never` or `always`
// only, anything else refusing the load and naming the key; the environment's form over the file's, refused the same.
TEST(NodeConfigTest, MediaRelayStrangersIsReadAndAnythingElseRefused) {
  EnvGuard config("PP_CONFIG");
  EnvGuard old_config("PP_BROWSER_CONFIG");
  const auto load = [](const std::string& json) {
    pp::node::ResetActiveBackendForTest();
    const auto path = WriteConfig(json);
    auto loaded = Load(path);
    std::filesystem::remove(path);
    pp::node::ResetActiveBackendForTest();
    return loaded;
  };
  auto absent = load(R"({ "mesh": { "capabilities": { "media_relay": true } } })");
  ASSERT_TRUE(static_cast<bool>(absent)) << absent.error().message;
  EXPECT_EQ(absent->media_relay_strangers, pp::mesh::RelayStrangers::Always) << "absent: as before";
  auto never = load(R"({ "mesh": { "media_relay_strangers": "never" } })");
  ASSERT_TRUE(static_cast<bool>(never)) << never.error().message;
  EXPECT_EQ(never->media_relay_strangers, pp::mesh::RelayStrangers::Never);
  auto always = load(R"({ "mesh": { "media_relay_strangers": "always" } })");
  ASSERT_TRUE(static_cast<bool>(always)) << always.error().message;
  EXPECT_EQ(always->media_relay_strangers, pp::mesh::RelayStrangers::Always);
  for (const char* bad :
       {R"({ "mesh": { "media_relay_strangers": "sometimes" } })",
        R"({ "mesh": { "media_relay_strangers": "Never" } })", R"({ "mesh": { "media_relay_strangers": false } })",
        R"({ "mesh": { "media_relay_strangers": null } })", R"({ "mesh": { "media_relay_strangers": "" } })"}) {
    auto refused = load(bad);
    ASSERT_FALSE(static_cast<bool>(refused)) << bad;
    EXPECT_NE(refused.error().message.find("mesh.media_relay_strangers"), std::string::npos) << refused.error().message;
  }

  using pp::mesh::RelayStrangers;
  EXPECT_EQ(pp::node::MediaRelayStrangersWithEnv(RelayStrangers::Never, nullptr).value(), RelayStrangers::Never);
  EXPECT_EQ(pp::node::MediaRelayStrangersWithEnv(RelayStrangers::Never, "").value(), RelayStrangers::Never)
      << "empty: not set";
  EXPECT_EQ(pp::node::MediaRelayStrangersWithEnv(RelayStrangers::Never, "always").value(), RelayStrangers::Always);
  EXPECT_EQ(pp::node::MediaRelayStrangersWithEnv(RelayStrangers::Always, "never").value(), RelayStrangers::Never);
  auto refused = pp::node::MediaRelayStrangersWithEnv(RelayStrangers::Never, "off");
  ASSERT_FALSE(static_cast<bool>(refused)) << "a wrong value is refused, never read as always";
  EXPECT_NE(refused.error().message.find("PP_NODE_MEDIA_RELAY_STRANGERS"), std::string::npos);
}

TEST(NodeConfigTest, NoFileNamedIsTheDefaults) {
  EnvGuard config("PP_CONFIG");
  EnvGuard old_config("PP_CONFIG");
  EnvGuard old_old_config("PP_BROWSER_CONFIG");
  pp::node::ResetActiveBackendForTest();
  Args args("");
  auto loaded = pp::node::LoadNodeConfig(args.argc(), args.data());
  ASSERT_TRUE(static_cast<bool>(loaded)) << loaded.error().message;
  EXPECT_TRUE(loaded->data_dir.empty());
  EXPECT_TRUE(loaded->node.empty());
  EXPECT_TRUE(pp::node::NodeConfigPath(args.argc(), args.data()).empty());
  SetEnv("PP_BROWSER_CONFIG", "/etc/pp-node/old.json");
  EXPECT_EQ(pp::node::NodeConfigPath(args.argc(), args.data()), "/etc/pp-node/old.json") << "the old name, still read";
  SetEnv("PP_CONFIG", "/etc/pp-node/config.json");
  EXPECT_EQ(pp::node::NodeConfigPath(args.argc(), args.data()), "/etc/pp-node/config.json") << "the new name wins";
}

// A file's registration that a built-in backend replaces is said, not silently dropped.
TEST(NodeConfigTest, AReplacedRegistrationIsSaid) {
  pp::node::NodeConfig loaded;
  loaded.registration.base_url = "https://api.example.test/api/relay";
  loaded.registration.relay_id = "relay:prod";
  auto file = pp::node::TryParseObject(R"({ "registration": { "base_url": "https://mine.example.test/api/relay" } })");
  ASSERT_TRUE(file.has_value());
  const auto note = pp::node::IgnoredRegistrationNote(*file, loaded, "prod");
  ASSERT_TRUE(note.has_value());
  EXPECT_NE(note->find("ignored: backend 'prod' uses its own (https://api.example.test/api/relay)"), std::string::npos);
  EXPECT_NE(note->find("PP_NODE_REGISTRATION_BASE_URL"), std::string::npos);
  auto id_only = pp::node::TryParseObject(R"({ "registration": { "relay_id": "relay:mine" } })");
  EXPECT_TRUE(pp::node::IgnoredRegistrationNote(*id_only, loaded, "prod").has_value());
}

TEST(NodeConfigTest, ARegistrationThatRunsOrNoneIsNotSaid) {
  pp::node::NodeConfig loaded;
  loaded.registration.base_url = "https://mine.example.test/api/relay";
  auto same = pp::node::TryParseObject(R"({ "registration": { "base_url": "https://mine.example.test/api/relay" } })");
  EXPECT_FALSE(pp::node::IgnoredRegistrationNote(*same, loaded, "custom").has_value())
      << "a custom backend runs the file's";
  auto none = pp::node::TryParseObject(R"({ "mesh": {} })");
  EXPECT_FALSE(pp::node::IgnoredRegistrationNote(*none, loaded, "prod").has_value());
  auto empty = pp::node::TryParseObject(R"({ "registration": {} })");
  EXPECT_FALSE(pp::node::IgnoredRegistrationNote(*empty, loaded, "prod").has_value());
}
