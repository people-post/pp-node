#include "app/NodeMetrics.h"

#include "core/product/status/ProcessMetrics.h"
#include "core/types/ProtocolIds.h"
#include "mesh/host/MeshHost.h"

#include <chrono>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

const std::vector<MetricLabelKey>& NodeServiceProtocolLabels() {
  static const std::vector<MetricLabelKey> labels = {
      {kRpcChatProtocolId, "rpc_chat"},
      {kRpcHistoryProtocolId, "rpc_history"},
      {kRpcPeerAnnounceProtocolId, "rpc_peer_announce"},
      {kRpcBroadcastProtocolId, "rpc_broadcast"},
      {kBlobProtocolId, "blob"},
      {kRealtimeProtocolId, "realtime"},
  };
  return labels;
}

void WriteNodeMetrics(MetricsRegistry& r, const mesh::MeshOperatorSnapshot& snap) {
  const char* capability = "Services this node serves (1 = serving).";
  r.Gauge("pp_node_capability", capability, {{"service", "circuit_relay"}}).Set(snap.serving.circuit_relay ? 1 : 0);
  r.Gauge("pp_node_capability", capability, {{"service", "media_relay"}}).Set(snap.serving.media_relay ? 1 : 0);
  r.Gauge("pp_node_capability", capability, {{"service", "dht"}}).Set(snap.serving.dht ? 1 : 0);
  if (!snap.running) {
    return;
  }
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
  const auto set_seconds = [&](const char* name, const auto& value) {
    r.Gauge("pp_node_limit_seconds", interval, {{"limit", name}})
        .Set(value ? std::chrono::duration<double>(*value).count() : 0.0);
  };
  set_seconds("min_rekey_interval", limits.min_rekey_interval);
  set_seconds("turn_budget", limits.turn_budget);
  set_seconds("unanswered_send_window", limits.unanswered_send_window);
}

NodeMetricsCollectors RegisterNodeMetrics(NodeBootstrapResult& boot) {
  MetricsRegistry& registry = MetricsRegistry::Global();
  NodeMetricsCollectors collectors;
  collectors.process = RegisterProcessMetrics(registry);
  if (boot.mesh) {
    // The mesh writes into the registry it was made with: MetricsRegistry::Global() (NodeBootstrap).
    boot.mesh->CollectOperatorMetrics(NodeServiceProtocolLabels());
  }
  NodeBootstrapResult* node = &boot;
  collectors.node = ScopedMetricsCollector(registry, [node](MetricsRegistry& r) {
    if (node->mesh) {
      WriteNodeMetrics(r, node->mesh->OperatorSnapshot());
    }
  });
  return collectors;
}

} // namespace pp::node
