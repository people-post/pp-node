#pragma once

#include "app/NodeBootstrap.h"
#include "common/metrics/MetricsRegistry.h"

#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

/**
 * pp-node's scrape-time metrics (the dashboard in packaging/pp-node/monitoring reads them): process,
 * build / capabilities, the mesh's role, links, traffic and budgets, relay load and DHT ops, read at each scrape
 * from `boot`'s mesh operator snapshot (MeshHost::OperatorSnapshot; the scrape must not run on the mesh's io lane).
 * Reset the returned collector before `boot`'s mesh stops.
 */
ScopedMetricsCollector RegisterNodeMetrics(NodeBootstrapResult& boot);

} // namespace pp::node
