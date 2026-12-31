#include "app/NodeEnvOverlay.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <optional>
#include <string>
#include <utility>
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

} // namespace

// An on/off setting takes every form core's ParseBoolEnv reads; anything else keeps what the config had.
TEST(NodeEnvOverlayTest, OnOffSettingsTakeEveryForm) {
  EnvGuard guard("PP_NODE_CAP_DHT");
  pp::node::NodeConfig config;
  for (const auto& [value, expected] : std::initializer_list<std::pair<const char*, bool>>{
           {"1", true}, {"No", false}, {"TRUE", true}, {"off", false}, {" yes ", true}, {"0", false}, {"on", true}}) {
    SetEnv("PP_NODE_CAP_DHT", value);
    pp::node::ApplyPpNodeConfigEnvOverlays(config);
    EXPECT_EQ(config.mesh.capabilities.dht, expected) << value;
  }
  SetEnv("PP_NODE_CAP_DHT", "maybe");
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_TRUE(config.mesh.capabilities.dht) << "an unreadable value keeps the config's";
}

TEST(NodeEnvOverlayTest, ParsesBootstrapPeersCsv) {
  const auto peers = pp::node::ParsePpNodeBootstrapPeersCsv(
      " /ip4/1.2.3.4/udp/443/adp/2/p2p/abc ,,/ip4/5.6.7.8/udp/443/adp/2/p2p/def ");
  ASSERT_EQ(peers.size(), 2u);
  EXPECT_EQ(peers[0], "/ip4/1.2.3.4/udp/443/adp/2/p2p/abc");
  EXPECT_EQ(peers[1], "/ip4/5.6.7.8/udp/443/adp/2/p2p/def");
  EXPECT_TRUE(pp::node::ParsePpNodeBootstrapPeersCsv("").empty());
}

TEST(NodeEnvOverlayTest, AppliesConfigEnvOverlays) {
  EnvGuard g1("PP_NODE_DATA_DIR");
  EnvGuard g3("PP_NODE_BOOTSTRAP_PEERS");
  EnvGuard g4("PP_NODE_CAP_CIRCUIT_RELAY");
  EnvGuard g5("PP_NODE_CAP_MEDIA_RELAY");
  EnvGuard g5b("PP_NODE_CAP_DHT");
  EnvGuard g5c("PP_NODE_CAP_LEDGER_GATEWAY");
  EnvGuard g6("PP_NODE_ADVERTISE_MULTIADDRS");
  EnvGuard g7("PP_NODE_MESH_PUBLISH");
  EnvGuard g7b("PP_NODE_MESH_HEARTBEAT");
  EnvGuard g8("PP_NODE_AMP_UDP_PORT");
  EnvGuard g9("PP_NODE_REGISTRATION_BASE_URL");
  EnvGuard g10("PP_NODE_DHT_K");

  pp::node::NodeConfig config;
  config.data_dir = "/old";
  config.mesh.bootstrap_peers = {"/ip4/9.9.9.9/udp/443/adp/2/p2p/x"};
  config.mesh.amp_udp_port = 0;
  config.mesh.capabilities.circuit_relay = false;
  config.mesh.capabilities.media_relay = false;
  config.mesh.capabilities.dht = false;
  config.mesh.capabilities.ledger_gateway = false;
  config.mesh.mesh_publish = false;
  config.registration.base_url = "https://backend.example.test/api/relay";

  SetEnv("PP_NODE_DATA_DIR", "/var/lib/pp-node");
  SetEnv("PP_NODE_BOOTSTRAP_PEERS", "/ip4/1.1.1.1/udp/443/adp/2/p2p/a,/ip4/2.2.2.2/udp/443/adp/2/p2p/b");
  SetEnv("PP_NODE_AMP_UDP_PORT", "443");
  SetEnv("PP_NODE_CAP_CIRCUIT_RELAY", "true");
  SetEnv("PP_NODE_CAP_MEDIA_RELAY", "0");
  SetEnv("PP_NODE_CAP_DHT", "yes");
  SetEnv("PP_NODE_CAP_LEDGER_GATEWAY", "1");
  SetEnv("PP_NODE_ADVERTISE_MULTIADDRS", "/ip4/8.8.8.8/udp/443/adp/2/p2p/seed");
  SetEnv("PP_NODE_REGISTRATION_BASE_URL", "https://backend.example.test/api/relay");
  SetEnv("PP_NODE_DHT_K", "3");

  pp::node::ApplyPpNodeConfigEnvOverlays(config);

  EXPECT_EQ(config.data_dir, "/var/lib/pp-node");
  EXPECT_EQ(config.mesh.amp_udp_port, 0) << "the port is NodeBootstrap's (ReadAmpUdpPortEnv), not the overlay's";
  ASSERT_EQ(config.mesh.bootstrap_peers.size(), 2u);
  EXPECT_EQ(config.mesh.bootstrap_peers[0], "/ip4/1.1.1.1/udp/443/adp/2/p2p/a");
  EXPECT_TRUE(config.mesh.capabilities.circuit_relay);
  EXPECT_FALSE(config.mesh.capabilities.media_relay);
  EXPECT_TRUE(config.mesh.capabilities.dht);
  EXPECT_TRUE(config.mesh.capabilities.ledger_gateway);
  ASSERT_EQ(config.mesh.advertise_multiaddrs.size(), 1u);
  EXPECT_EQ(config.mesh.advertise_multiaddrs[0], "/ip4/8.8.8.8/udp/443/adp/2/p2p/seed");
  EXPECT_TRUE(config.mesh.mesh_publish);
  EXPECT_FALSE(config.mesh.mesh_heartbeat) << "publishing does not turn the heartbeat on";
  EXPECT_EQ(config.registration.base_url, "https://backend.example.test/api/relay");
  EXPECT_EQ(config.mesh.dht.k_bucket_size, 3);
}

// The heartbeat tells the directory when this node is up and from where: only an operator's explicit choice
// turns it on.
// PP_NODE_AMP_UDP_PORT: a port 0-65535 or the start stops, as `mesh.amp_udp_port` past 65535 does in the file.
TEST(NodeEnvOverlayTest, TheAmpPortFromTheEnvironmentIsAPortOrTheStartStops) {
  const auto unset = pp::node::ReadAmpUdpPortEnv(nullptr);
  ASSERT_TRUE(unset);
  EXPECT_FALSE(*unset);
  for (const auto& [text, port] :
       std::vector<std::pair<const char*, int>>{{"443", 443}, {"0", 0}, {"1", 1}, {"65535", 65535}, {" 8443 ", 8443}}) {
    const auto read = pp::node::ReadAmpUdpPortEnv(text);
    ASSERT_TRUE(read) << text;
    ASSERT_TRUE(*read) << text;
    EXPECT_EQ(**read, port) << text;
  }
  for (const char* text : {"65536", "70000", "-1", "443abc", "abc", "4.43", " ", "99999999999"}) {
    const auto read = pp::node::ReadAmpUdpPortEnv(text);
    ASSERT_FALSE(read) << text;
    EXPECT_NE(read.error().message.find("PP_NODE_AMP_UDP_PORT"), std::string::npos) << read.error().message;
    EXPECT_NE(read.error().message.find("is not a UDP port"), std::string::npos) << read.error().message;
  }
}

TEST(NodeEnvOverlayTest, TheHeartbeatIsTheOperatorsChoice) {
  EnvGuard heartbeat("PP_NODE_MESH_HEARTBEAT");
  pp::node::NodeConfig config;
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_FALSE(config.mesh.mesh_heartbeat);
  SetEnv("PP_NODE_MESH_HEARTBEAT", "1");
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_TRUE(config.mesh.mesh_heartbeat);
}

// relay.content_sha256 is off unless config or the environment turns it on; an unparsable value keeps the config's.
TEST(NodeEnvOverlayTest, RelayContentSha256ComesFromTheEnvironment) {
  EnvGuard guard("PP_NODE_RELAY_CONTENT_SHA256");
  pp::node::NodeConfig config;
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_FALSE(config.relay_content_sha256);
  SetEnv("PP_NODE_RELAY_CONTENT_SHA256", "true");
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_TRUE(config.relay_content_sha256);
  SetEnv("PP_NODE_RELAY_CONTENT_SHA256", "maybe");
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_TRUE(config.relay_content_sha256);
  SetEnv("PP_NODE_RELAY_CONTENT_SHA256", "0");
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_FALSE(config.relay_content_sha256);
}

// mesh.capacity from the environment: a positive count, anything else keeps what the config said.
TEST(NodeEnvOverlayTest, CapacitiesComeFromTheEnvironment) {
  EnvGuard reservations("PP_NODE_CAPACITY_RESERVATIONS");
  EnvGuard bridges("PP_NODE_CAPACITY_BRIDGES");
  EnvGuard calls("PP_NODE_CAPACITY_GROUP_CALLS");
  pp::node::NodeConfig config;
  config.mesh.capacity.bridges = 100;
  SetEnv("PP_NODE_CAPACITY_RESERVATIONS", "40");
  SetEnv("PP_NODE_CAPACITY_BRIDGES", "-1");
  SetEnv("PP_NODE_CAPACITY_GROUP_CALLS", "many");
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_EQ(config.mesh.capacity.reservations, 40u);
  EXPECT_EQ(config.mesh.capacity.bridges, 100u) << "a bad value keeps the config's";
  EXPECT_EQ(config.mesh.capacity.group_calls, 0u);
}

/** Every PP_NODE_LIMITS_* name, and the deprecated PP_NODE_CAPACITY_LINKS, unset while a test runs. */
struct LimitsEnv {
  EnvGuard max_links{"PP_NODE_LIMITS_MAX_LINKS"};
  EnvGuard max_pending{"PP_NODE_LIMITS_MAX_PENDING_INBOUND"};
  EnvGuard per_source{"PP_NODE_LIMITS_PER_SOURCE"};
  EnvGuard max_sources{"PP_NODE_LIMITS_MAX_SOURCES"};
  EnvGuard per_association{"PP_NODE_LIMITS_PER_ASSOCIATION"};
  EnvGuard opens{"PP_NODE_LIMITS_OPENS"};
  EnvGuard rekey{"PP_NODE_LIMITS_MIN_REKEY_INTERVAL_MS"};
  EnvGuard turn{"PP_NODE_LIMITS_TURN_BUDGET_US"};
  EnvGuard unanswered{"PP_NODE_LIMITS_UNANSWERED_SEND_WINDOW_MS"};
  EnvGuard old_links{"PP_NODE_CAPACITY_LINKS"};
};

// mesh.limits from the environment (pp-cpp-core v4's keys): the link table positive, Amp's budgets, the rekey interval,
// the turn budget and the unanswered-send window 0 or more (0 turns one off); anything else keeps the config's, and an
// unset one stays unset (the serving node's preset).
TEST(NodeEnvOverlayTest, LimitsComeFromTheEnvironment) {
  LimitsEnv env;
  pp::node::NodeConfig config;
  config.mesh.limits.max_pending_inbound = 64;
  config.mesh.limits.per_source = 128;
  SetEnv("PP_NODE_LIMITS_MAX_LINKS", "20000");
  SetEnv("PP_NODE_LIMITS_MAX_PENDING_INBOUND", "0");
  SetEnv("PP_NODE_LIMITS_PER_SOURCE", "12x");
  SetEnv("PP_NODE_LIMITS_MAX_SOURCES", "32768");
  SetEnv("PP_NODE_LIMITS_PER_ASSOCIATION", "512");
  SetEnv("PP_NODE_LIMITS_OPENS", "0");
  SetEnv("PP_NODE_LIMITS_MIN_REKEY_INTERVAL_MS", "5000");
  SetEnv("PP_NODE_LIMITS_TURN_BUDGET_US", "20000");
  SetEnv("PP_NODE_LIMITS_UNANSWERED_SEND_WINDOW_MS", "30000");
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  const pp::node::mesh::MeshLimits& limits = config.mesh.limits;
  EXPECT_EQ(limits.max_links, std::optional<size_t>(20000));
  EXPECT_EQ(limits.max_pending_inbound, std::optional<size_t>(64))
      << "the link table is positive: 0 keeps the config's";
  EXPECT_EQ(limits.per_source, std::optional<uint32_t>(128)) << "not a number: keeps the config's";
  EXPECT_EQ(limits.max_sources, std::optional<size_t>(32768));
  EXPECT_EQ(limits.per_association, std::optional<uint32_t>(512));
  EXPECT_EQ(limits.opens, std::optional<uint32_t>(0)) << "0: that budget off";
  EXPECT_EQ(limits.min_rekey_interval, std::optional<std::chrono::milliseconds>(5000));
  EXPECT_EQ(limits.turn_budget, std::optional<std::chrono::microseconds>(20000));
  EXPECT_EQ(limits.unanswered_send_window, std::optional<std::chrono::milliseconds>(30000));

  SetEnv("PP_NODE_LIMITS_PER_ASSOCIATION", "4294967296");
  SetEnv("PP_NODE_LIMITS_UNANSWERED_SEND_WINDOW_MS", "-1");
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_EQ(config.mesh.limits.per_association, std::optional<uint32_t>(512)) << "out of range keeps the config's";
  EXPECT_EQ(config.mesh.limits.unanswered_send_window, std::optional<std::chrono::milliseconds>(30000))
      << "negative keeps the config's";

  SetEnv("PP_NODE_LIMITS_UNANSWERED_SEND_WINDOW_MS", "0");
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_EQ(config.mesh.limits.unanswered_send_window, std::optional<std::chrono::milliseconds>(0)) << "0: off";
}

// A deployed node's PP_NODE_CAPACITY_LINKS keeps working (warned) as the link table's size, until the new name is set.
TEST(NodeEnvOverlayTest, TheOldLinksNameIsReadAsMaxLinksUnlessTheNewOneIsSet) {
  LimitsEnv env;
  pp::node::NodeConfig config;
  config.mesh.limits.max_links = 1000;
  SetEnv("PP_NODE_CAPACITY_LINKS", "20000");
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_EQ(config.mesh.limits.max_links, std::optional<size_t>(20000)) << "the environment over the file";

  SetEnv("PP_NODE_LIMITS_MAX_LINKS", "30000");
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_EQ(config.mesh.limits.max_links, std::optional<size_t>(30000)) << "the new name wins";

  pp::node::NodeConfig fresh;
  UnsetEnv("PP_NODE_LIMITS_MAX_LINKS");
  SetEnv("PP_NODE_CAPACITY_LINKS", "-5");
  pp::node::ApplyPpNodeConfigEnvOverlays(fresh);
  EXPECT_FALSE(fresh.mesh.limits.max_links.has_value()) << "a bad old value is ignored";
}

constexpr const char kQaRelayId[] = "relay:AQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQE";
constexpr const char kProdRelayId[] = "relay:AgICAgICAgICAgICAgICAgICAgICAgICAgICAgICAgI";

// A relay's address is its origin and its relay id: the relay the node registers at is expected to prove
// `registration.relay_id` (PP_NODE_REGISTRATION_RELAY_ID), defaulting to the compiled prod relay's id with the
// compiled prod URL only.
TEST(NodeEnvOverlayTest, TheRegistrationRelaysIdComesFromItsAddress) {
  EnvGuard url("PP_NODE_REGISTRATION_BASE_URL");
  EnvGuard relay_id("PP_NODE_REGISTRATION_RELAY_ID");
  const std::string prod = "https://backend.example.test/api/relay";
  pp::node::NodeConfig config;
  config.registration.base_url = prod;
  config.registration.relay_id = kProdRelayId;
  SetEnv("PP_NODE_REGISTRATION_BASE_URL", "https://qa.example.test/api/relay");
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_TRUE(config.registration.relay_id.empty()) << "another relay: the file's relay id was the old one's";
  SetEnv("PP_NODE_REGISTRATION_RELAY_ID", kQaRelayId);
  pp::node::ApplyPpNodeConfigEnvOverlays(config);
  EXPECT_EQ(config.registration.relay_id, kQaRelayId);

  pp::node::ServiceEndpointConfig compiled{.base_url = prod + "/"};
  pp::node::DefaultNodeRegistrationRelayId(compiled, prod, kProdRelayId);
  EXPECT_EQ(compiled.relay_id, kProdRelayId) << "the compiled URL: the compiled relay id";
  pp::node::ServiceEndpointConfig other{.base_url = "https://other.example.test/api/relay"};
  pp::node::DefaultNodeRegistrationRelayId(other, prod, kProdRelayId);
  EXPECT_TRUE(other.relay_id.empty()) << "another URL: none (first use, with a warning)";
  pp::node::ServiceEndpointConfig named{.base_url = prod, .relay_id = kQaRelayId};
  pp::node::DefaultNodeRegistrationRelayId(named, prod, kProdRelayId);
  EXPECT_EQ(named.relay_id, kQaRelayId) << "a named one stays";
}

// Outside a developer build the node refuses to register at a relay its address names no relay id for,
// and says which setting is missing; the build's placeholder or a value not of the form is refused in every build; the
// compiled prod URL, however spelled, takes the compiled relay id.
TEST(NodeEnvOverlayTest, ARegistrationRelayWithoutItsRelayIdIsRefusedOutsideDeveloperBuilds) {
  const pp::node::ServiceEndpointConfig unnamed{.base_url = "https://relay.example.test/api/relay"};
  const std::string problem = pp::node::NodeRegistrationIdProblem(unnamed, false);
  EXPECT_NE(problem.find("registration.relay_id"), std::string::npos) << problem;
  EXPECT_NE(problem.find("PP_NODE_REGISTRATION_RELAY_ID"), std::string::npos) << problem;
  EXPECT_EQ(pp::node::NodeRegistrationIdProblem(unnamed, true), "") << "a developer build: first use, warned";
  EXPECT_EQ(pp::node::NodeRegistrationIdProblem({.base_url = unnamed.base_url, .relay_id = kQaRelayId}, false), "");
  EXPECT_EQ(pp::node::NodeRegistrationIdProblem({}, false), "") << "no registration URL: nothing to refuse";
  const pp::node::ServiceEndpointConfig pending{.base_url = unnamed.base_url, .relay_id = "pending"};
  EXPECT_NE(pp::node::NodeRegistrationIdProblem(pending, true).find("placeholder"), std::string::npos)
      << "the placeholder fails closed, a developer build too";
  const pp::node::ServiceEndpointConfig peer_id{.base_url = unnamed.base_url,
                                                .relay_id = "QmTWkSQAcGsETogTFKrPJ3GzdHG3vP9UwXVyp2HeK9YBvP"};
  EXPECT_NE(pp::node::NodeRegistrationIdProblem(peer_id, true), "") << "a PeerId is no relay id";

  // The user-run Pi's env (`PP_NODE_REGISTRATION_BASE_URL`), spelled as an operator might: the compiled URL.
  const std::string compiled = "https://api.pp.peoplepost.org/api/relay";
  for (const char* spelled :
       {"https://api.pp.peoplepost.org/api/relay", "https://api.pp.peoplepost.org/api/relay/",
        "HTTPS://API.pp.peoplepost.org:443/api/relay", " https://api.pp.peoplepost.org/api/relay "}) {
    pp::node::ServiceEndpointConfig registration{.base_url = spelled};
    pp::node::DefaultNodeRegistrationRelayId(registration, compiled, kProdRelayId);
    EXPECT_EQ(registration.relay_id, kProdRelayId) << spelled;
  }
  pp::node::ServiceEndpointConfig qa{.base_url = "https://api-qa.pp.peoplepost.org/api/relay"};
  pp::node::DefaultNodeRegistrationRelayId(qa, compiled, kProdRelayId);
  EXPECT_TRUE(qa.relay_id.empty()) << "QA is another relay: PP_NODE_REGISTRATION_RELAY_ID names it";
}
