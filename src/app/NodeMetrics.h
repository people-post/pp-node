#pragma once

#include "app/NodeBootstrap.h"
#include "common/metrics/MetricsRegistry.h"
#include "mesh/host/MeshHostViews.h"

#include <vector>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

/**
 * pp-node's metrics for its status server's /metrics (the dashboard in packaging/pp-node/monitoring reads them), each
 * part from its owner (pp-specs BA014): the process and build (pp-cpp-core's RegisterProcessMetrics); the mesh's
 * reachability, links, Amp traffic and budgets, open channels, relay load and DHT ops (pp-cpp-mesh's operator metrics,
 * with the node's service protocols as channel labels); and the node's own, written here (WriteNodeMetrics).
 */
struct NodeMetricsCollectors {
  ScopedMetricsCollector process;
  ScopedMetricsCollector node;
  /** Stop the process and node collectors (the mesh's go with the mesh). Before `boot`'s mesh stops. */
  void Reset() {
    node.Reset();
    process.Reset();
  }
};

/** The node's service protocols beside the mesh's own in `pp_amp_channels_open` (core's protocol ids). */
const std::vector<MetricLabelKey>& NodeServiceProtocolLabels();

/**
 * The node's own series from one operator snapshot: `pp_node_capability` (the services it serves), and while the mesh
 * runs `pp_node_role`, `pp_node_limit` and `pp_node_limit_seconds` (the role and limits it runs with).
 */
void WriteNodeMetrics(MetricsRegistry& registry, const mesh::MeshOperatorSnapshot& snap);

/**
 * Turn the metrics on, in MetricsRegistry::Global() (the status server's): the node's are read at each scrape from
 * `boot`'s mesh operator snapshot (MeshHost::OperatorSnapshot: never on the mesh's io lane). From the thread that
 * started the mesh. Reset the result before `boot`'s mesh stops.
 */
NodeMetricsCollectors RegisterNodeMetrics(NodeBootstrapResult& boot);

} // namespace pp::node
