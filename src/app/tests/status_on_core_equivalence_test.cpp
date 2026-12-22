// The status server on pp-cpp-core and the mesh's metrics (pp-specs BA014), against the copies they replace: every
// request of a matrix answers the same through both, and the metrics render the same series. The old copies go once
// this passes.
#include "app/NodeMetrics.h"
#include "app/NodeStatus.h"
#include "app/StatusHttpProtocol.h"

#include "core/product/status/ProcessMetrics.h"
#include "common/ValueJson.h"
#include "common/metrics/MetricsRegistry.h"
#include "mesh/host/MeshOperatorMetrics.h"
#include "amp/L3/TrafficClass.h"
#include "amp/link/Types.h"
#include "core/types/ProtocolIds.h"
#include "mesh/dht/DhtTypes.h"
#include "mesh/discovery/DirectoryTypes.h"
#include "mesh/host/AmpLinkConfig.h"
#include "mesh/host/MeshHostViews.h"
#include "mesh/l4/shared/L4ProtocolIds.h"
#include "mesh/reachability/Reachability.h"
#include "mesh/reachability/dial_back/DialBackTypes.h"
#include "mesh/reachability/punch/PunchTypes.h"
#include "core/product/os/OsProcessStats.h"
#include "core/product/AppVersion.h"
#include "core/product/BuildInfo.h"

#include "core/product/os/OsProcessStats.h"
#include "core/product/AppVersion.h"
#include "core/product/BuildInfo.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include "node/Names.h"

namespace pp::node {
namespace old_metrics {
using namespace ::pp::core;

// pp-node's metrics before the move, as they were (CollectMesh reads a snapshot instead of taking it).
double UnixSeconds(const std::chrono::system_clock::time_point at) {
  return std::chrono::duration<double>(at.time_since_epoch()).count();
}

void CollectProcess(MetricsRegistry& r, const std::chrono::steady_clock::time_point started) {
  r.Gauge("pp_process_uptime_seconds", "Seconds since this process started.")
      .Set(std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
  const OsProcessStats stats = ReadOsProcessStats();
  if (!stats.available) {
    return;
  }
  r.Gauge("pp_process_cpu_seconds", "User + system CPU seconds used (monotonic; use rate()).").Set(stats.cpu_seconds);
  r.Gauge("pp_process_resident_memory_bytes", "Resident memory.").Set(static_cast<double>(stats.resident_bytes));
  r.Gauge("pp_process_threads", "OS threads.").Set(static_cast<double>(stats.threads));
  r.Gauge("pp_process_open_fds", "Open file descriptors.").Set(static_cast<double>(stats.open_fds));
}

/**
 * Shipped L4 protocol ids → metric label. Peers pick the ids they open, so
 * anything else is `other`: the label set stays fixed.
 */
const std::vector<MetricLabelKey> kChannelProtocolLabels = {
    {mesh::kDirectoryProtocolId, "directory"},
    {mesh::kDhtProtocolId, "dht"},
    {mesh::kReachProtocolId, "reach"},
    {mesh::kAmpPunchProtocolId, "punch"},
    {mesh::kCircuitProtocolId, "circuit"},
    {pp::amp::kAmpCircuitCarrierProtocolId, "circuit_carrier"},
    {kRpcChatProtocolId, "rpc_chat"},
    {kRpcHistoryProtocolId, "rpc_history"},
    {kRpcPeerAnnounceProtocolId, "rpc_peer_announce"},
    {kRpcBroadcastProtocolId, "rpc_broadcast"},
    {kBlobProtocolId, "blob"},
    {kRealtimeProtocolId, "realtime"},
    {mesh::kDatagramRelayProtocolId, "datagram_relay"},
};

void CollectChannels(MetricsRegistry& r, const std::unordered_map<std::string, size_t>& open) {
  const char* help = "Open Amp L3 channels across all links, by protocol.";
  for (const auto& [label, count] : FixedLabelCounts(open, kChannelProtocolLabels)) {
    r.Gauge("pp_amp_channels_open", help, {{"protocol", label}}).Set(static_cast<double>(count));
  }
}

/**
 * Everything from one operator snapshot (pp-cpp-mesh v11.2): no Amp, relay server or DHT
 * pointer. The scrape runs on the status HTTP thread, never on the io lane, as OperatorSnapshot asks. While Amp is down
 * the snapshot is empty: the services read 0 and the reachability `unknown` (the engine a stopped mesh keeps is a fresh
 * one, so that is what the old read gave too), and the Amp series are not updated.
 */
// What the links sent by traffic class (pp-specs traffic-classes TC012): whether priorities work shows in the frames
// that waited and in how long (each class's median and 95th percentile, from Amp's histogram's bucket bounds).
void CollectTraffic(MetricsRegistry& r, const pp::amp::TrafficStats& traffic) {
  const char* frames =
      "Amp frames by traffic class: sent, of those waited in the send queue, refused, deadline dropped.";
  const char* bytes = "Amp frame bytes sent, by traffic class.";
  const char* delay = "How long a class's frames waited to be sent (ms; bucket bound), by quantile, since start.";
  for (size_t i = 0; i < pp::amp::kTrafficClassCount; ++i) {
    const auto cls = static_cast<pp::amp::TrafficClass>(i);
    const std::string name = pp::amp::TrafficClassName(cls);
    const pp::amp::TrafficClassStats& c = traffic.Of(cls);
    r.Counter("pp_amp_traffic_frames_total", frames, {{"class", name}, {"event", "sent"}}).Mirror(c.frames);
    r.Counter("pp_amp_traffic_frames_total", frames, {{"class", name}, {"event", "waited"}}).Mirror(c.waited);
    r.Counter("pp_amp_traffic_frames_total", frames, {{"class", name}, {"event", "refused"}}).Mirror(c.refused);
    r.Counter("pp_amp_traffic_frames_total", frames, {{"class", name}, {"event", "deadline_dropped"}})
        .Mirror(c.deadline_drops);
    r.Counter("pp_amp_traffic_bytes_total", bytes, {{"class", name}}).Mirror(c.bytes);
    for (const auto& [q, label] : {std::pair{0.5, "0.5"}, std::pair{0.95, "0.95"}}) {
      r.Gauge("pp_amp_traffic_queue_delay_ms", delay, {{"class", name}, {"quantile", label}})
          .Set(static_cast<double>(std::max<int64_t>(0, c.DelayQuantileMs(q))));
    }
  }
}

void CollectMesh(MetricsRegistry& r, const mesh::MeshOperatorSnapshot& snap) {
  const char* capability = "Services this node serves (1 = serving).";
  r.Gauge("pp_node_capability", capability, {{"service", "circuit_relay"}}).Set(snap.serving.circuit_relay ? 1 : 0);
  r.Gauge("pp_node_capability", capability, {{"service", "media_relay"}}).Set(snap.serving.media_relay ? 1 : 0);
  r.Gauge("pp_node_capability", capability, {{"service", "dht"}}).Set(snap.serving.dht ? 1 : 0);

  const mesh::ReachabilitySnapshot& reach = snap.reachability;
  const char* status = "Reachability verdict (1 = current).";
  for (const mesh::ReachabilityStatus s :
       {mesh::ReachabilityStatus::Unknown, mesh::ReachabilityStatus::Checking, mesh::ReachabilityStatus::Reachable,
        mesh::ReachabilityStatus::OutboundOnly, mesh::ReachabilityStatus::Blocked}) {
    r.Gauge("pp_reachability_status", status, {{"status", mesh::ReachabilityStatusKey(s)}})
        .Set(reach.status == s ? 1 : 0);
  }
  const char* signal = "Reachability probe signals (1 = true).";
  const mesh::ReachabilitySignals& sig = reach.signals;
  r.Gauge("pp_reachability_signal", signal, {{"signal", "dial_back_ok"}}).Set(sig.dial_back_ok ? 1 : 0);
  r.Gauge("pp_reachability_signal", signal, {{"signal", "seed_dial_ok"}}).Set(sig.seed_dial_ok ? 1 : 0);
  r.Gauge("pp_reachability_signal", signal, {{"signal", "upnp_mapped"}}).Set(sig.upnp_mapped ? 1 : 0);
  r.Gauge("pp_reachability_signal", signal, {{"signal", "public_ipv4"}}).Set(sig.has_public_listen_ip ? 1 : 0);
  r.Gauge("pp_reachability_signal", signal, {{"signal", "global_ipv6"}}).Set(sig.has_global_ipv6 ? 1 : 0);

  if (snap.running) {
    const char* role = "The role the mesh runs as: its link table and Amp's budgets (1 = current).";
    for (const mesh::MeshRole each : {mesh::MeshRole::Desktop, mesh::MeshRole::Phone, mesh::MeshRole::ServingNode}) {
      r.Gauge("pp_node_role", role, {{"role", mesh::MeshRoleName(each)}}).Set(snap.role == each ? 1 : 0);
    }
    // What the mesh runs with (pp-cpp-mesh v12): the role's preset with the operator's mesh.limits applied, each set.
    const mesh::MeshLimits& limits = snap.limits;
    const char* limit = "The limits the mesh runs with: the link table and Amp's budgets (0 = that budget off).";
    const auto set_limit = [&](const char* name, const auto& value) {
      r.Gauge("pp_node_limit", limit, {{"limit", name}}).Set(value ? static_cast<double>(*value) : 0.0);
    };
    set_limit("max_links", limits.max_links);
    set_limit("max_pending_inbound", limits.max_pending_inbound);
    set_limit("per_source", limits.per_source);
    set_limit("max_sources", limits.max_sources);
    set_limit("per_association", limits.per_association);
    set_limit("opens", limits.opens);
    const char* interval =
        "The mesh's time limits: a peer's rekeys at most this often, the io lane's turn budget, "
        "how long a link's sends go unanswered before it is probed (0 = off).";
    r.Gauge("pp_node_limit_seconds", interval, {{"limit", "min_rekey_interval"}})
        .Set(limits.min_rekey_interval ? std::chrono::duration<double>(*limits.min_rekey_interval).count() : 0.0);
    r.Gauge("pp_node_limit_seconds", interval, {{"limit", "turn_budget"}})
        .Set(limits.turn_budget ? std::chrono::duration<double>(*limits.turn_budget).count() : 0.0);
    r.Gauge("pp_node_limit_seconds", interval, {{"limit", "unanswered_send_window"}})
        .Set(limits.unanswered_send_window ? std::chrono::duration<double>(*limits.unanswered_send_window).count()
                                           : 0.0);
    // The link count is live; the open channels are as the io lane last counted them (each scrape asks for the next),
    // so they are a scrape interval old (zeros before the first).
    r.Gauge("pp_link_active", "Amp links in the link table.").Set(static_cast<double>(snap.links));
    const pp::adp::EndpointStats& traffic = snap.datagrams;
    const char* datagrams = "Amp UDP datagrams, by direction.";
    const char* bytes = "Amp UDP datagram bytes, by direction.";
    const char* reliable = "Amp reliable packets: first sends, retransmits, and given up after the retry cap.";
    r.Counter("pp_amp_datagrams_total", datagrams, {{"direction", "sent"}}).Mirror(traffic.tx_datagrams);
    r.Counter("pp_amp_datagrams_total", datagrams, {{"direction", "received"}}).Mirror(traffic.rx_datagrams);
    r.Counter("pp_amp_bytes_total", bytes, {{"direction", "sent"}}).Mirror(traffic.tx_bytes);
    r.Counter("pp_amp_bytes_total", bytes, {{"direction", "received"}}).Mirror(traffic.rx_bytes);
    r.Counter("pp_amp_datagrams_rejected_total", "Received datagrams no association took (bad HMAC / decode).")
        .Mirror(traffic.rx_rejected);
    r.Counter("pp_amp_reliable_packets_total", reliable, {{"event", "sent"}}).Mirror(traffic.reliable_sent);
    r.Counter("pp_amp_reliable_packets_total", reliable, {{"event", "retransmitted"}}).Mirror(traffic.retransmits);
    r.Counter("pp_amp_reliable_packets_total", reliable, {{"event", "lost"}}).Mirror(traffic.reliable_lost);
    const pp::amp::PeerLinkBudgetStats& budgets = snap.budgets;
    const char* refused =
        "What Amp's per-peer budgets turned away or held, by reason (datagrams, channel opens, rekeys).";
    r.Counter("pp_amp_budget_refusals_total", refused, {{"reason", "over_source"}}).Mirror(budgets.over_source);
    r.Counter("pp_amp_budget_refusals_total", refused, {{"reason", "over_association"}})
        .Mirror(budgets.over_association);
    r.Counter("pp_amp_budget_refusals_total", refused, {{"reason", "opens_refused"}}).Mirror(budgets.opens_refused);
    r.Counter("pp_amp_budget_refusals_total", refused, {{"reason", "rekeys_held"}}).Mirror(budgets.rekeys_held);
    r.Counter("pp_amp_budget_refusals_total", refused, {{"reason", "rekey_acks_ignored"}})
        .Mirror(budgets.rekey_acks_ignored);
    CollectTraffic(r, snap.traffic);
    CollectChannels(r, snap.open_channels_by_protocol);
  }

  if (snap.parked_relays) {
    r.Gauge("pp_circuit_parked_relays", "Relays holding a reservation for this node (rendezvous parking).")
        .Set(static_cast<double>(*snap.parked_relays));
  }
  if (snap.circuit_relay) {
    const mesh::CircuitRelayRuntimeStats& load = *snap.circuit_relay;
    const char* tunnels = "Circuit relay tunnels open, by state.";
    r.Gauge("pp_circuit_relay_tunnels", tunnels, {{"state", "bridged"}}).Set(static_cast<double>(load.active_bridges));
    r.Gauge("pp_circuit_relay_tunnels", tunnels, {{"state", "setup"}}).Set(static_cast<double>(load.pending_tunnels));
    r.Gauge("pp_circuit_relay_reservations", "Answerers parked on this relay.")
        .Set(static_cast<double>(load.reservations));
    r.Counter("pp_circuit_relay_bytes_total", "Bytes spliced through circuit relay bridges (both directions).")
        .Mirror(load.bytes_relayed);
  }

  if (snap.media_relay) {
    const mesh::MediaRelayRuntimeStats& load = *snap.media_relay;
    r.Gauge("pp_media_relay_sessions", "Hosted media relay sessions with participants.")
        .Set(static_cast<double>(load.active_sessions));
    r.Gauge("pp_media_relay_participants", "Participants across hosted media relay sessions.")
        .Set(static_cast<double>(load.active_participants));
  }

  if (snap.dht) {
    const mesh::DhtOpsStats& ops = *snap.dht;
    const char* inbound = "DHT requests served, by op.";
    r.Gauge("pp_dht_records", "DHT records cached.").Set(static_cast<double>(ops.cached_records));
    r.Counter("pp_dht_inbound_requests_total", inbound, {{"op", "find_peer"}}).Mirror(ops.inbound_find_peer);
    r.Counter("pp_dht_inbound_requests_total", inbound, {{"op", "store"}}).Mirror(ops.inbound_store);
    r.Counter("pp_dht_inbound_rate_limited_total", "DHT requests refused by the per-peer rate limit.")
        .Mirror(ops.inbound_rate_limited);
    r.Counter("pp_dht_store_rejected_total", "DHT stores rejected.").Mirror(ops.store_rejected);
    r.Counter("pp_dht_lookups_total", "DHT find_peer lookups issued.").Mirror(ops.find_peer_issued);
  }
}

} // namespace old_metrics

namespace {

StatusHttpSnapshot OldSnapshot(const NodeStatusSnapshot& in) {
  StatusHttpSnapshot out;
  out.edition = in.edition;
  out.services = in.services;
  out.dormant = in.dormant;
  out.host_running = in.host_running;
  out.listen_multiaddr = in.listen_multiaddr;
  out.listen_multiaddrs = in.listen_multiaddrs;
  out.peer_id = in.peer_id;
  out.circuit_relay = in.circuit_relay;
  out.media_relay = in.media_relay;
  out.dht = in.dht;
  out.reachability_json = in.reachability_json;
  out.dht_json = in.dht_json;
  out.owner_status = in.owner_status;
  return out;
}

std::vector<NodeStatusSnapshot> Snapshots() {
  std::vector<NodeStatusSnapshot> all;
  all.emplace_back(); // before the node runs
  NodeStatusSnapshot full;
  full.edition = "plus";
  full.services = {"ledger", "relay"};
  full.dormant = {"files"};
  full.host_running = true;
  full.listen_multiaddr = "/ip6/2001:db8::1/udp/443/adp/2/p2p/12D3KooWTest";
  full.listen_multiaddrs = {full.listen_multiaddr, "/ip4/203.0.113.5/udp/443/adp/2/p2p/12D3KooWTest"};
  full.peer_id = "12D3KooWTest";
  full.circuit_relay = true;
  full.dht = true;
  full.dht_json = R"({"started":true,"cached_records":2})";
  full.reachability_json = R"({"status":"reachable","path":"direct","seed_dial_ok":true})";
  all.push_back(full);
  NodeStatusSnapshot owned = full;
  owned.media_relay = true;
  owned.reachability_json = R"({"status":"blocked","reason":"carrier_nat"})";
  NodeOwnerStatus owner;
  owner.version = "11.4.0";
  owner.started_at_ms = 1797552000000LL;
  owner.update_due = "a newer release is out";
  owner.in_use.accounts = 2;
  owner.in_use.messages_held = 5;
  owner.in_use.calls_today = 3;
  owned.owner_status = owner;
  all.push_back(owned);
  NodeStatusSnapshot broken;
  broken.edition = "custom";
  broken.reachability_json = "not json";
  broken.dht_json = "[1,2]";
  all.push_back(broken);
  NodeStatusSnapshot empty_reach;
  empty_reach.reachability_json = "";
  empty_reach.listen_multiaddr = "/ip4/198.51.100.7/udp/1/adp/2";
  all.push_back(empty_reach);
  return all;
}

struct Answer {
  int code;
  std::string type;
  std::string body;
  bool operator==(const Answer&) const = default;
};

std::ostream& operator<<(std::ostream& os, const Answer& a) {
  return os << a.code << " " << a.type << " " << a.body;
}

} // namespace

// Every request of the matrix (paths, methods, tokens, queries, a browser's Origin, Host headers, content types,
// bodies, the lab's and the loopback's routes, both kinds of bind, each snapshot) answers the same.
TEST(StatusOnCoreEquivalenceTest, EveryRequestAnswersAsBefore) {
  const std::vector<std::string> paths = {"/status",        "/healthz", "/metrics", "/dht/find",
                                          "/control/state", "/nope",    "/",        "/status/x"};
  const std::vector<std::string> methods = {"GET", "HEAD", "POST", "PUT", "DELETE"};
  const std::vector<std::pair<std::string, std::string>> tokens = {{"", ""},
                                                                   {"s3cret", ""},
                                                                   {"s3cret", "Bearer s3cret"},
                                                                   {"s3cret", "bearer s3cret"},
                                                                   {"s3cret", "Bearer nope"},
                                                                   {"", "Bearer anything"}};
  const std::vector<std::string> queries = {"", "peer_id=12D3KooWabc", "peer_id=bad!", "peer_id=", "x=1"};
  const std::vector<std::string> hosts = {"127.0.0.1:18518", "[::1]:18518", "localhost", "evil.example:18518", ""};
  const std::vector<std::string> types = {"application/json", "Application/JSON; charset=utf-8", "text/plain", ""};
  const std::vector<std::string> bodies = {R"({"state":"draining"})", R"({"state":"bogus"})", "nope"};
  const std::vector<::pp::core::StatusHttpBind> binds = {{"127.0.0.1", 18518}, {"0.0.0.0", 18518}};
  const std::vector<NodeStatusSnapshot> snapshots = Snapshots();

  size_t compared = 0;
  for (const ::pp::core::StatusHttpBind& bind : binds) {
    for (int lab = 0; lab < 2; ++lab) {
      for (int refuse = 0; refuse < 2; ++refuse) {
        std::vector<std::string> old_calls;
        std::vector<std::string> new_calls;
        const auto actions_for = [&](std::vector<std::string>& calls) {
          NodeStatusActions actions;
          if (lab == 1) {
            actions.dht_find = [&calls](const std::string& peer) {
              calls.push_back("find " + peer);
              return peer.size() % 2 == 0;
            };
          }
          if (::pp::core::IsLoopbackStatusBindHost(bind.host)) { // as main sets it
            actions.set_state = [&calls, refuse](const std::string& state) {
              calls.push_back("state " + state);
              return refuse == 0;
            };
          }
          return actions;
        };
        const NodeStatusActions new_actions = actions_for(new_calls);
        const NodeStatusActions old_node_actions = actions_for(old_calls);
        StatusHttpActions old_actions;
        old_actions.dht_find = old_node_actions.dht_find;
        old_actions.set_state = old_node_actions.set_state;

        for (const NodeStatusSnapshot& snap : snapshots) {
          const StatusHttpSnapshot old_snap = OldSnapshot(snap);
          ::pp::core::StatusHttpHost host;
          host.status = [&snap] { return NodeStatusObject(snap); };
          host.health = [&snap] { return NodeHealthObject(snap.host_running); };
          host.routes = ::pp::core::StatusHttpRoutesFor(bind, NodeStatusRoutes(new_actions));
          for (const std::string& path : paths) {
            for (const std::string& method : methods) {
              for (const auto& [token, authorization] : tokens) {
                for (const std::string& query : queries) {
                  for (int origin = 0; origin < 2; ++origin) {
                    for (const std::string& host_header : hosts) {
                      for (const std::string& type : types) {
                        for (const std::string& body : bodies) {
                          StatusHttpRequest old_request;
                          old_request.method = method;
                          old_request.path = path;
                          old_request.query = query;
                          old_request.authorization = authorization;
                          old_request.content_type = type;
                          old_request.host = host_header;
                          old_request.has_origin = origin == 1;
                          old_request.origin = origin == 1 ? "https://evil.example" : "";
                          old_request.remote_addr = "127.0.0.1";
                          old_request.body = body;
                          ::pp::core::StatusHttpRequest new_request;
                          new_request.method = method;
                          new_request.path = path;
                          new_request.query = query;
                          new_request.authorization = authorization;
                          new_request.content_type = type;
                          new_request.host = host_header;
                          new_request.has_origin = origin == 1;
                          new_request.origin = old_request.origin;
                          new_request.remote_addr = "127.0.0.1";
                          new_request.body = body;
                          StatusHttpAuthConfig old_auth;
                          old_auth.bearer_token = token;
                          ::pp::core::StatusHttpAuthConfig new_auth;
                          new_auth.bearer_token = token;

                          const StatusHttpResponse was =
                              HandleStatusHttpRequest(old_request, old_auth, old_snap, old_actions);
                          const ::pp::core::StatusHttpResponse is =
                              ::pp::core::HandleStatusHttpRequest(new_request, new_auth, host);
                          ASSERT_EQ((Answer{is.status_code, is.content_type, is.body}),
                                    (Answer{was.status_code, was.content_type, was.body}))
                              << method << " " << path << "?" << query << " token=" << token
                              << " auth=" << authorization << " origin=" << origin << " host=" << host_header
                              << " type=" << type << " body=" << body << " bind=" << bind.host << " lab=" << lab;
                          ++compared;
                        }
                      }
                    }
                  }
                }
              }
            }
          }
        }
        EXPECT_EQ(new_calls, old_calls) << "the routes ran as often, with the same arguments";
      }
    }
  }
  EXPECT_GT(compared, 100000u);
}

// The bind parsing and the loopback test are core's now: they read every spec as before.
TEST(StatusOnCoreEquivalenceTest, BindsParseAsBefore) {
  for (const char* spec :
       {"127.0.0.1:18518", "9090", "", "   ", "[::1]:18518", "[::1]", "[::1]18518", "0.0.0.0:0", "host:", ":80",
        "localhost:65535", "localhost:65536", "a:b", " 10.0.0.1:80 ", "[]:80", "18518x", "0"}) {
    const auto was = ParseStatusHttpBind(spec);
    const auto is = ::pp::core::ParseStatusHttpBind(spec);
    ASSERT_EQ(is.has_value(), was.has_value()) << spec;
    if (is) {
      EXPECT_EQ(is->host, was->host) << spec;
      EXPECT_EQ(is->port, was->port) << spec;
    }
  }
  for (const char* host : {"127.0.0.1", "LOCALHOST", "::1", " ::1 ", "0.0.0.0", "192.168.1.1", "[::1]", ""}) {
    EXPECT_EQ(::pp::core::IsLoopbackStatusBindHost(host), IsLoopbackStatusBindHost(host)) << host;
  }
  EXPECT_EQ(std::string(::pp::core::kDefaultStatusHttpBindHost), std::string(kDefaultStatusHttpBindHost));
}

namespace {

std::set<std::string> Lines(const std::string& text) {
  std::set<std::string> lines;
  std::istringstream in(text);
  for (std::string line; std::getline(in, line);) {
    if (!line.empty()) {
      lines.insert(line);
    }
  }
  return lines;
}

/** A snapshot with every series set (a running node serving all three services). */
mesh::MeshOperatorSnapshot BusySnapshot() {
  mesh::MeshOperatorSnapshot snap;
  snap.running = true;
  snap.local_peer_id = "12D3KooWTest";
  snap.role = mesh::MeshRole::ServingNode;
  snap.limits.max_links = 512;
  snap.limits.max_pending_inbound = 64;
  snap.limits.per_source = 0;
  snap.limits.max_sources = 1000;
  snap.limits.per_association = 77;
  snap.limits.opens = 9;
  snap.limits.min_rekey_interval = std::chrono::milliseconds(1500);
  snap.limits.turn_budget = std::chrono::microseconds(2500);
  snap.serving = {true, true, true};
  snap.reachability.status = mesh::ReachabilityStatus::Reachable;
  snap.reachability.signals.dial_back_ok = true;
  snap.reachability.signals.upnp_mapped = true;
  snap.links = 17;
  snap.open_channels_by_protocol = {{mesh::kDhtProtocolId, 3},
                                    {kRpcChatProtocolId, 2},
                                    {kRealtimeProtocolId, 1},
                                    {mesh::kDatagramRelayProtocolId, 4},
                                    {"/someone/else/1.0.0", 5}};
  snap.datagrams.tx_datagrams = 100;
  snap.datagrams.rx_datagrams = 90;
  snap.datagrams.tx_bytes = 10000;
  snap.datagrams.rx_bytes = 9000;
  snap.datagrams.rx_rejected = 3;
  snap.datagrams.reliable_sent = 50;
  snap.datagrams.retransmits = 4;
  snap.datagrams.reliable_lost = 1;
  snap.budgets.over_source = 2;
  snap.budgets.over_association = 3;
  snap.budgets.opens_refused = 4;
  snap.budgets.rekeys_held = 5;
  snap.budgets.rekey_acks_ignored = 6;
  for (size_t i = 0; i < snap.traffic.classes.size(); ++i) {
    auto& c = snap.traffic.classes[i];
    c.frames = 10 + i;
    c.bytes = 1000 + i;
    c.waited = i;
    c.refused = i % 2;
    c.deadline_drops = i % 3;
    c.delay_buckets[i % c.delay_buckets.size()] = c.frames;
  }
  snap.parked_relays = 2;
  snap.circuit_relay = mesh::CircuitRelayRuntimeStats{};
  snap.circuit_relay->active_bridges = 3;
  snap.circuit_relay->pending_tunnels = 1;
  snap.circuit_relay->reservations = 4;
  snap.circuit_relay->bytes_relayed = 12345;
  snap.media_relay = mesh::MediaRelayRuntimeStats{};
  snap.media_relay->active_sessions = 2;
  snap.media_relay->active_participants = 5;
  snap.dht = mesh::DhtOpsStats{};
  snap.dht->cached_records = 8;
  snap.dht->inbound_find_peer = 11;
  snap.dht->inbound_store = 12;
  snap.dht->inbound_rate_limited = 13;
  snap.dht->store_rejected = 14;
  snap.dht->find_peer_issued = 15;
  return snap;
}

} // namespace

// The mesh's series (pp-cpp-mesh's operator metrics with the node's protocols) and the node's own render the same
// lines (help, type and every series) as the old collector, for a busy node and for a stopped mesh.
TEST(StatusOnCoreEquivalenceTest, MeshAndNodeSeriesRenderAsBefore) {
  for (const mesh::MeshOperatorSnapshot& snap : {BusySnapshot(), mesh::MeshOperatorSnapshot{}}) {
    MetricsRegistry was;
    old_metrics::CollectMesh(was, snap);
    MetricsRegistry is;
    mesh::WriteMeshOperatorMetrics(is, snap, NodeServiceProtocolLabels());
    WriteNodeMetrics(is, snap);
    const auto was_lines = Lines(was.RenderPrometheus());
    EXPECT_EQ(Lines(is.RenderPrometheus()), was_lines) << "running=" << snap.running;
    EXPECT_GT(was_lines.size(), snap.running ? 100u : 10u);
  }
}

// The process and build series are core's now: the same lines, the values aside (they are the clock's).
TEST(StatusOnCoreEquivalenceTest, ProcessSeriesRenderAsBefore) {
  const auto without_values = [](const std::string& text) {
    std::set<std::string> lines;
    for (const std::string& line : Lines(text)) {
      lines.insert(line.starts_with("#") ? line : line.substr(0, line.rfind(' ')));
    }
    return lines;
  };
  MetricsRegistry was;
  was.Gauge("pp_build_info", "This build (value is always 1).",
            {{"version", AppVersionString()}, {"commit", BuildCommit()}, {"tag", BuildTag()}})
      .Set(1);
  was.Gauge("pp_process_start_time_seconds", "Process start, Unix seconds.")
      .Set(old_metrics::UnixSeconds(std::chrono::system_clock::now()));
  old_metrics::CollectProcess(was, std::chrono::steady_clock::now());
  MetricsRegistry is;
  ScopedMetricsCollector process = ::pp::core::RegisterProcessMetrics(is);
  EXPECT_EQ(without_values(is.RenderPrometheus()), without_values(was.RenderPrometheus()));
}

} // namespace pp::node
