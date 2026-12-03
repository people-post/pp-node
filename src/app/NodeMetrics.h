#pragma once

#include "app/NodeBootstrap.h"
#include "common/metrics/MetricsRegistry.h"

#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

/**
 * pp-node's scrape-time metrics (node-monitoring M1; names in NODE_METRICS.md): process,
 * build / capabilities, media relay load and DHT ops, read from `boot` at each scrape. Reset the
 * returned collector before `boot`'s mesh stops.
 */
ScopedMetricsCollector RegisterNodeMetrics(NodeBootstrapResult& boot);

} // namespace pp::node
