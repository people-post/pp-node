#include "app/NodeConfigLoad.h"
#include "common/ValueJson.h"
#include "foundation/data/Config.h"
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

/** The node's keys as one string, to compare two loads. */
std::string Dump(const pp::node::NodeConfig& c) {
  pp::node::Object o;
  o.set("mesh", pp::node::MeshConfigToObject(c.mesh));
  o.set("registration", pp::node::ServiceEndpointToObject(c.registration));
  o.set("data_dir", c.data_dir);
  o.set("relay_content_sha256", c.relay_content_sha256);
  o.set("node", c.node);
  return pp::node::DumpJson(o);
}

/**
 * The app's loader, projected to the node's keys: what pp-node read before it had a loader of its own. The app's
 * Config (its foundation/data/Config.h) is the app's own: this test is built only in its tree.
 */
std::string AppLoad(const std::string& path) {
  pp::node::ResetActiveBackendForTest();
  Args args(path);
  auto app = pbr::Config::Load(args.argc(), args.data(), pbr::Config::Fallback::None);
  if (!app) {
    return "error: " + app.error().message;
  }
  pp::node::NodeConfig node;
  node.mesh = app->mesh;
  node.registration = app->registration;
  node.data_dir = app->data_dir;
  node.relay_content_sha256 = app->relay_content_sha256;
  node.node = app->node;
  return Dump(node);
}

std::string NodeLoad(const std::string& path) {
  pp::node::ResetActiveBackendForTest();
  Args args(path);
  auto node = pp::node::LoadNodeConfig(args.argc(), args.data());
  return node ? Dump(*node) : "error: " + node.error().message;
}

const char* kFiles[] = {
    R"({})",
    R"({ "config_version": 1 })",
    R"({ "config_version": 2 })",
    R"({ "config_version": "x", "mesh": { "amp_udp_port": 5 } })",
    R"(not json)",
    R"({ "theme": "themes/dark.rcss", "llm": { "model": "m" }, "search": { "provider": "x" } })",
    R"({ "data_dir": "/var/lib/pp-node", "relay": { "content_sha256": true } })",
    R"({ "data_dir": 5, "relay": { "content_sha256": "yes" } })",
    R"({ "relay": 3, "mesh": 7, "registration": [] })",
    R"({ "registration": { "base_url": "https://mine.example.test/api/relay", "relay_id": "relay:mine" } })",
    R"({ "registration": { "relay_id": "relay:only" } })",
    R"({ "mesh": { "amp_udp_port": 443, "mesh_publish": true, "mesh_heartbeat": true,
                   "advertise_multiaddrs": ["/ip4/203.0.113.5/udp/443/adp/2"],
                   "bootstrap_peers": ["/ip4/198.51.100.7/udp/443/adp/2/p2p/QmSeed"],
                   "capabilities": { "circuit_relay": true, "media_relay": false, "dht": true },
                   "capacity": { "links": 100, "group_calls": 4 }, "dht": { "k_bucket_size": 8 } } })",
    // pp-cpp-core v4: the link table is mesh.limits.max_links; the old mesh.capacity.links above is read into it, warned.
    R"({ "mesh": { "limits": { "max_links": 20000, "opens": 0, "turn_budget_us": 5000, "per_source": "x" },
                   "capacity": { "links": 100, "reservations": 40 } } })",
    R"({ "mesh": { "limits": { "unanswered_send_window_ms": 30000, "min_rekey_interval_ms": 0 } } })",
    R"({ "mesh": { "capabilities": { "dht": true } } })",
    R"({ "node": { "relay": { "enabled": true, "retention_days": 3 } } })",
    R"({ "backend": { "env": "custom" }, "relay": { "base_url": "https://r.example.test/api/relay" },
         "registration": { "base_url": "https://reg.example.test/api/relay", "relay_id": "relay:reg" } })",
    R"({ "backend": { "env": "custom" } })",
    R"({ "backend": { "env": "staging" }, "registration": { "base_url": "https://mine.example.test/api/relay" } })",
    R"({ "backend": { "env": "dev" } })",
    R"({ "backend": { "env": "nonsense" } })",
};

/** Every file in kFiles, and no file, loaded both ways under the build's backends as they stand. */
void ExpectBothLoadersAgree(const std::string& build) {
  EXPECT_EQ(NodeLoad(""), AppLoad("")) << build << ": no file";
  for (const char* json : kFiles) {
    const auto path = WriteConfig(json);
    EXPECT_EQ(NodeLoad(path.string()), AppLoad(path.string())) << build << ": " << json;
    std::filesystem::remove(path);
  }
  const std::string missing = (std::filesystem::temp_directory_path() / "pp-node-config-missing.json").string();
  EXPECT_EQ(NodeLoad(missing), AppLoad(missing)) << build << ": a file that is not there";
}

} // namespace

// pp-node's own loader reads what the app's loader gave it (built only with the app), for every file and build here.
TEST(NodeConfigTest, TheNodesLoaderAgreesWithTheAppsInABuildWithNoBackend) {
  EnvGuard origin("PP_ORIGIN");
  EnvGuard old_origin("PP_BROWSER_ORIGIN");
  EnvGuard config("PP_CONFIG");
  EnvGuard old_config("PP_BROWSER_CONFIG");
  ExpectBothLoadersAgree("no compiled backend");
  pp::node::ResetActiveBackendForTest();
}

TEST(NodeConfigTest, TheNodesLoaderAgreesWithTheAppsInAStoreBuild) {
  EnvGuard origin("PP_ORIGIN");
  EnvGuard old_origin("PP_BROWSER_ORIGIN");
  EnvGuard config("PP_CONFIG");
  EnvGuard old_config("PP_BROWSER_CONFIG");
  pp::node::CompiledOrigins compiled;
  compiled.prod = "https://api.example.test";
  compiled.prod_relay_id = "relay:prod";
  compiled.staging = "https://staging.example.test";
  compiled.staging_relay_id = "relay:staging";
  compiled.kind = pp::node::BuildKind::Store;
  pp::node::ScopedCompiledOriginsForTest scoped(compiled);
  ExpectBothLoadersAgree("store build");
}

TEST(NodeConfigTest, TheNodesLoaderAgreesWithTheAppsInATesterBuild) {
  EnvGuard origin("PP_ORIGIN");
  EnvGuard old_origin("PP_BROWSER_ORIGIN");
  EnvGuard config("PP_CONFIG");
  EnvGuard old_config("PP_BROWSER_CONFIG");
  pp::node::CompiledOrigins compiled;
  compiled.prod = "https://api.example.test";
  compiled.staging = "https://staging.example.test";
  compiled.staging_relay_id = "relay:staging";
  compiled.dev = "https://dev.example.test";
  compiled.kind = pp::node::BuildKind::Tester;
  pp::node::ScopedCompiledOriginsForTest scoped(compiled);
  ExpectBothLoadersAgree("tester build");
}

TEST(NodeConfigTest, TheNodesLoaderAgreesWithTheAppsUnderAnOriginOverride) {
  EnvGuard origin("PP_ORIGIN");
  EnvGuard old_origin("PP_BROWSER_ORIGIN");
  EnvGuard relay_id("PP_RELAY_ID");
  EnvGuard old_relay_id("PP_BROWSER_RELAY_ID");
  EnvGuard config("PP_CONFIG");
  EnvGuard old_config("PP_BROWSER_CONFIG");
  pp::node::CompiledOrigins compiled;
  compiled.prod = "https://api.example.test";
  compiled.prod_relay_id = "relay:prod";
  pp::node::ScopedCompiledOriginsForTest scoped(compiled);
  SetEnv("PP_ORIGIN", "https://lab.example.test");
  SetEnv("PP_RELAY_ID", "relay:lab");
  ExpectBothLoadersAgree("PP_ORIGIN");
}
