#include "app/NodeMetrics.h"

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

#include <algorithm>
#include <chrono>
#include <string>
#include <utility>
#include <unordered_map>
#include <vector>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;
namespace {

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

void CollectMesh(MetricsRegistry& r, mesh::MeshHost& mesh) {
  const mesh::MeshOperatorSnapshot snap = mesh.OperatorSnapshot();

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

} // namespace

ScopedMetricsCollector RegisterNodeMetrics(NodeBootstrapResult& boot) {
  MetricsRegistry& registry = MetricsRegistry::Global();
  registry
      .Gauge("pp_build_info", "This build (value is always 1).",
             {{"version", AppVersionString()}, {"commit", BuildCommit()}, {"tag", BuildTag()}})
      .Set(1);
  registry.Gauge("pp_process_start_time_seconds", "Process start, Unix seconds.")
      .Set(UnixSeconds(std::chrono::system_clock::now()));
  const auto started = std::chrono::steady_clock::now();
  NodeBootstrapResult* node = &boot;
  return ScopedMetricsCollector(registry, [node, started](MetricsRegistry& r) {
    CollectProcess(r, started);
    if (node->mesh) {
      CollectMesh(r, *node->mesh);
    }
  });
}

} // namespace pp::node
