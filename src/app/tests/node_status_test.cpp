#include "app/NodeMetrics.h"
#include "app/NodeStatus.h"

#include "common/ValueJson.h"
#include "common/metrics/MetricsRegistry.h"
#include "core/product/status/StatusHttpProtocol.h"

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node {
namespace {

/** What the status server answers with the node's host (core's handler, the node's status, health and routes). */
StatusHttpResponse Ask(const StatusHttpRequest& request, const NodeStatusSnapshot& snap,
                       const NodeStatusActions& actions = {}, const StatusHttpAuthConfig& auth = {},
                       const StatusHttpBind& bind = {}) {
  StatusHttpHost host;
  host.status = [&snap] { return NodeStatusObject(snap); };
  host.health = [&snap] { return NodeHealthObject(snap.host_running); };
  host.routes = StatusHttpRoutesFor(bind, NodeStatusRoutes(actions));
  return HandleStatusHttpRequest(request, auth, host);
}

StatusHttpRequest Get(const std::string& path, const std::string& query = {}) {
  StatusHttpRequest request;
  request.method = "GET";
  request.path = path;
  request.query = query;
  return request;
}

} // namespace

TEST(NodeStatusTest, HealthzAndStatus) {
  NodeStatusSnapshot snap;
  snap.host_running = true;
  snap.listen_multiaddr = "/ip6/2001:db8::1/udp/443/adp/2/p2p/12D3KooWTest";
  snap.listen_multiaddrs = {snap.listen_multiaddr, "/ip4/10.0.0.5/udp/443/adp/2/p2p/12D3KooWTest"};
  snap.peer_id = "12D3KooWtest";
  snap.circuit_relay = true;
  snap.media_relay = false;
  snap.dht = true;
  snap.dht_json = R"({"started":true,"cached_records":2})";
  snap.reachability_json = R"({"status":"reachable","path":"relayed","reason":"carrier_nat","seed_dial_ok":true})";

  const auto h = Ask(Get("/healthz"), snap);
  EXPECT_EQ(h.status_code, 200);
  EXPECT_EQ(h.body, R"({"ok":true,"host_running":true})");
  snap.host_running = false;
  EXPECT_EQ(Ask(Get("/healthz"), snap).body, R"({"ok":false,"host_running":false})") << "down: not ok";
  snap.host_running = true;

  const auto s = Ask(Get("/status"), snap);
  EXPECT_EQ(s.status_code, 200);
  EXPECT_EQ(s.content_type, "application/json");
  auto sj = TryParseObject(s.body);
  ASSERT_TRUE(sj);
  EXPECT_EQ(sj->getString("status").value_or(""), "reachable");
  EXPECT_TRUE(sj->getIf<bool>("host_running").value_or(false));
  const Object* said = sj->getObject("reach"); // HN008: the owner's words beside the mesh's keys
  ASSERT_NE(said, nullptr);
  EXPECT_EQ(said->getString("answer").value_or(""), "public_node");
  EXPECT_EQ(said->getString("text").value_or(""), "Reachable through a public node.");
  EXPECT_NE(said->getString("reason").value_or("").find("carrier NAT"), std::string::npos);
  EXPECT_FALSE(said->getString("try").value_or("").empty());
  EXPECT_EQ(sj->getString("listen").value_or(""), snap.listen_multiaddr);
  const auto* listen_addrs = sj->getArray("listen_addrs");
  ASSERT_NE(listen_addrs, nullptr);
  ASSERT_EQ(listen_addrs->elements.size(), 2u);
  EXPECT_EQ(asString(listen_addrs->elements[0]).value_or(""), snap.listen_multiaddrs[0]);
  EXPECT_EQ(sj->getString("peer_id").value_or(""), snap.peer_id);
  EXPECT_TRUE(sj->getIf<bool>("circuit_relay").value_or(false));
  EXPECT_FALSE(sj->getIf<bool>("media_relay").value_or(true));
  EXPECT_TRUE(sj->getIf<bool>("dht").value_or(false));
  ASSERT_NE(sj->getObject("dht_stats"), nullptr);
  EXPECT_EQ(sj->getObject("dht_stats")->getIf<int64_t>("cached_records").value_or(0), 2);
}

// Before the node runs (the first-run page's server): the mesh's keys are absent, nothing serves, nothing is left out
// that a reader needs.
TEST(NodeStatusTest, StatusBeforeTheNodeRuns) {
  const Object status = NodeStatusObject({});
  EXPECT_FALSE(status.getIf<bool>("host_running").value_or(true));
  EXPECT_NE(status.getObject("reach"), nullptr);
  EXPECT_FALSE(status.contains("peer_id"));
  EXPECT_FALSE(status.contains("listen"));
  EXPECT_FALSE(status.contains("dht_stats"));
  EXPECT_FALSE(status.contains("edition"));
  EXPECT_FALSE(status.getIf<bool>("dht").value_or(true));
}

// A mesh's JSON that does not parse is left out, not an error.
TEST(NodeStatusTest, UnreadableMeshJsonIsLeftOut) {
  NodeStatusSnapshot snap;
  snap.reachability_json = "not json";
  snap.dht_json = "[1,2]";
  const Object status = NodeStatusObject(snap);
  EXPECT_FALSE(status.contains("status"));
  EXPECT_FALSE(status.contains("dht_stats"));
  EXPECT_NE(status.getObject("reach"), nullptr);
}

// home-node HN006: /status carries the owner's status (up, in use, payment) when the snapshot has it, else not.
TEST(NodeStatusTest, StatusCarriesTheOwnersStatus) {
  NodeStatusSnapshot snap;
  EXPECT_FALSE(NodeStatusObject(snap).contains("in_use"));
  NodeOwnerStatus owner;
  owner.version = "11.1.0";
  owner.started_at_ms = 1797552000000LL;
  owner.in_use.accounts = 2;
  owner.in_use.messages_held = 5;
  snap.owner_status = owner;
  const Object with = NodeStatusObject(snap);
  EXPECT_EQ(with.getString("version").value_or(""), "11.1.0");
  ASSERT_NE(with.getObject("in_use"), nullptr);
  EXPECT_EQ(with.getObject("in_use")->getIf<int64_t>("messages_held").value_or(0), 5);
  EXPECT_FALSE(with.contains("payment")) << "no relay with an owner: no payment section";
}

// projects/node-relay NR001, NR2: /status says which build answers, its services and the dormant ones; a snapshot that
// does not say leaves them out.
TEST(NodeStatusTest, StatusNamesTheEdition) {
  NodeStatusSnapshot snap;
  EXPECT_FALSE(NodeStatusObject(snap).getString("edition").has_value());
  snap.edition = "custom";
  snap.services = {"ledger", "relay"};
  snap.dormant = {"files"};
  const Object named = NodeStatusObject(snap);
  EXPECT_EQ(named.getString("edition").value_or(""), "custom");
  const auto* services = named.getArray("services");
  ASSERT_NE(services, nullptr);
  ASSERT_EQ(services->elements.size(), 2u);
  EXPECT_EQ(asString(services->elements[1]).value_or(""), "relay");
  const auto* dormant = named.getArray("dormant");
  ASSERT_NE(dormant, nullptr);
  ASSERT_EQ(dormant->elements.size(), 1u);
}

TEST(NodeStatusTest, DhtFindIsOffUnlessSetAndTakesOnlyAPeerId) {
  const NodeStatusSnapshot snap;
  const StatusHttpRequest find = Get("/dht/find", "peer_id=QmTWkSQAcGsETogTFKrPJ3GzdHG3vP9UwXVyp2HeK9YBvP");
  EXPECT_EQ(Ask(find, snap).status_code, 404);

  std::vector<std::string> asked;
  NodeStatusActions actions;
  actions.dht_find = [&](const std::string& peer_id) {
    asked.push_back(peer_id);
    return true;
  };
  const auto started = Ask(find, snap, actions);
  EXPECT_EQ(started.status_code, 202);
  EXPECT_EQ(started.body, R"({"started":true,"peer_id":"QmTWkSQAcGsETogTFKrPJ3GzdHG3vP9UwXVyp2HeK9YBvP"})");
  ASSERT_EQ(asked.size(), 1u);
  EXPECT_EQ(asked.front(), "QmTWkSQAcGsETogTFKrPJ3GzdHG3vP9UwXVyp2HeK9YBvP");

  for (const char* query : {"peer_id=Qm0l&x=1", "peer_id=", "x=1", ""}) {
    const auto bad = Ask(Get("/dht/find", query), snap, actions);
    EXPECT_EQ(bad.status_code, 400) << query;
    EXPECT_EQ(bad.body, R"({"error":"peer_id must be a base58 PeerId"})") << query;
  }
  EXPECT_EQ(asked.size(), 1u) << "not asked";

  StatusHttpAuthConfig auth;
  auth.bearer_token = "secret";
  EXPECT_EQ(Ask(find, snap, actions, auth).status_code, 401) << "behind the token too";
}

namespace {

StatusHttpResponse PostState(const std::string& body, const NodeStatusActions& actions,
                             const StatusHttpAuthConfig& auth = {}, const std::string& authorization = {},
                             const StatusHttpBind& bind = {}) {
  StatusHttpRequest request;
  request.method = "POST";
  request.path = "/control/state";
  request.authorization = authorization;
  request.content_type = "application/json; charset=utf-8";
  request.host = "127.0.0.1:18518";
  request.body = body;
  return Ask(request, {}, actions, auth, bind);
}

} // namespace

TEST(NodeStatusTest, ControlStateAppliesValidStates) {
  std::vector<std::string> applied;
  NodeStatusActions actions;
  actions.set_state = [&](const std::string& s) {
    applied.push_back(s);
    return true;
  };
  for (const char* state : {"draining", "retiring", "active"}) {
    const auto r = PostState(std::string(R"({"state":")") + state + R"("})", actions);
    EXPECT_EQ(r.status_code, 200) << state;
    EXPECT_EQ(r.body, std::string(R"({"state":")") + state + R"("})");
  }
  EXPECT_EQ(applied, (std::vector<std::string>{"draining", "retiring", "active"}));
}

TEST(NodeStatusTest, ControlStateRejectsBadInput) {
  bool called = false;
  NodeStatusActions actions;
  actions.set_state = [&](const std::string&) {
    called = true;
    return true;
  };
  for (const char* body : {R"({"state":"sleeping"})", "{}", "not json", R"({"state":1})"}) {
    const auto r = PostState(body, actions);
    EXPECT_EQ(r.status_code, 400) << body;
    EXPECT_EQ(r.body, R"({"error":"state must be active, draining or retiring"})");
  }
  EXPECT_FALSE(called);
}

TEST(NodeStatusTest, ControlStateRefusedMoveIs409) {
  NodeStatusActions actions;
  actions.set_state = [](const std::string&) { return false; };
  const auto r = PostState(R"({"state":"active"})", actions);
  EXPECT_EQ(r.status_code, 409);
  EXPECT_EQ(r.body, R"({"error":"state_change_refused"})");
}

// No callback (main sets none off loopback), or a bind that is not loopback: the route is closed.
TEST(NodeStatusTest, ControlStateClosedWithoutCallbackOrOffLoopback) {
  EXPECT_EQ(PostState(R"({"state":"draining"})", {}).status_code, 405);
  bool called = false;
  NodeStatusActions actions;
  actions.set_state = [&](const std::string&) {
    called = true;
    return true;
  };
  EXPECT_EQ(PostState(R"({"state":"draining"})", actions, {}, {}, StatusHttpBind{"0.0.0.0", 18518}).status_code, 405);
  EXPECT_FALSE(called);
}

TEST(NodeStatusTest, ControlStateHonoursBearerToken) {
  int calls = 0;
  NodeStatusActions actions;
  actions.set_state = [&](const std::string&) {
    ++calls;
    return true;
  };
  StatusHttpAuthConfig auth;
  auth.bearer_token = "s3cret";
  EXPECT_EQ(PostState(R"({"state":"draining"})", actions, auth).status_code, 401);
  EXPECT_EQ(PostState(R"({"state":"draining"})", actions, auth, "Bearer s3cret").status_code, 200);
  EXPECT_EQ(calls, 1);
}

// The node's route keeps the server's guards: a local client only, a JSON body.
TEST(NodeStatusTest, ControlStateRefusesBrowserAndRebindingRequests) {
  int calls = 0;
  NodeStatusActions actions;
  actions.set_state = [&](const std::string&) {
    ++calls;
    return true;
  };
  auto post = [&](const std::string& content_type, const std::string& host, bool origin) {
    StatusHttpRequest request;
    request.method = "POST";
    request.path = "/control/state";
    request.content_type = content_type;
    request.host = host;
    request.has_origin = origin;
    request.body = R"({"state":"retiring"})";
    return Ask(request, {}, actions).status_code;
  };
  EXPECT_EQ(post("text/plain", "127.0.0.1:18518", false), 415);
  EXPECT_EQ(post("application/json", "127.0.0.1:18518", true), 403);
  EXPECT_EQ(post("application/json", "evil.example:18518", false), 403);
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(post("application/json", "[::1]:18518", false), 200);
  EXPECT_EQ(calls, 1);
}

// The node's own series (the dashboard reads them): capabilities always, the role and limits while the mesh runs.
TEST(NodeStatusTest, NodeSeries) {
  mesh::MeshOperatorSnapshot snap;
  snap.serving.dht = true;
  MetricsRegistry stopped;
  WriteNodeMetrics(stopped, snap);
  const std::string down = stopped.RenderPrometheus();
  EXPECT_NE(down.find(R"(pp_node_capability{service="dht"} 1)"), std::string::npos) << down;
  EXPECT_NE(down.find(R"(pp_node_capability{service="circuit_relay"} 0)"), std::string::npos) << down;
  EXPECT_EQ(down.find("pp_node_role"), std::string::npos) << "no role while the mesh is down";

  snap.running = true;
  snap.role = mesh::MeshRole::ServingNode;
  snap.limits.max_links = 512;
  snap.limits.min_rekey_interval = std::chrono::milliseconds(1500);
  MetricsRegistry running;
  WriteNodeMetrics(running, snap);
  const std::string up = running.RenderPrometheus();
  EXPECT_NE(
      up.find(R"(pp_node_role{role=")" + std::string(mesh::MeshRoleName(mesh::MeshRole::ServingNode)) + R"("} 1)"),
      std::string::npos)
      << up;
  EXPECT_NE(up.find(R"(pp_node_limit{limit="max_links"} 512)"), std::string::npos) << up;
  EXPECT_NE(up.find(R"(pp_node_limit{limit="opens"} 0)"), std::string::npos) << "unset: 0" << up;
  EXPECT_NE(up.find(R"(pp_node_limit_seconds{limit="min_rekey_interval"} 1.5)"), std::string::npos) << up;
}

// The node's services count under their own labels in pp_amp_channels_open (beside the mesh's own).
TEST(NodeStatusTest, ServiceProtocolLabels) {
  std::vector<std::string> labels;
  for (const MetricLabelKey& each : NodeServiceProtocolLabels()) {
    labels.push_back(each.label);
  }
  EXPECT_EQ(labels, (std::vector<std::string>{"rpc_chat", "rpc_history", "rpc_peer_announce", "rpc_broadcast", "blob",
                                              "realtime"}));
}

} // namespace pp::node
