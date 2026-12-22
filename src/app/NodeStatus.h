#pragma once

#include "app/NodeOwnerStatus.h"
#include "core/product/status/StatusHttpProtocol.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

/**
 * The node's answers on its status server (pp-cpp-core's StatusHttpServer; pp-specs BA014): its `/status` and
 * `/healthz` bodies and its own routes. The server, the token, the guards on a POST and `/metrics` are core's.
 */

/** The status port's default (core's default host, loopback, with this port). Not the Amp port. */
inline constexpr uint16_t kDefaultStatusHttpBindPort = 18518;

/** What `/status` reports, read at each request. */
struct NodeStatusSnapshot {
  /**
   * Which build answers (projects/node-relay NR001): "node", "plus" or "custom". Empty: not said. For operators only:
   * clients find a service by what the node advertises, never by its build.
   */
  std::string edition;
  /** The services built in (with edition). */
  std::vector<std::string> services;
  /** Services this build lacks whose data is in the profile: kept, not served. */
  std::vector<std::string> dormant;
  bool host_running = false;
  std::string listen_multiaddr;
  /** Ranked advertised listen MAs (global /ip6 first when present). */
  std::vector<std::string> listen_multiaddrs;
  std::string peer_id;
  bool circuit_relay = false;
  bool media_relay = false;
  bool dht = false;
  /** Object JSON from ReachabilityEngine::FormatOpsStatusJson() (or "{}"). */
  std::string reachability_json = "{}";
  /** Object JSON from AmpDhtProtocol::FormatOpsStatusJson() when DHT is up. */
  std::string dht_json;
  /** The owner's status (home-node HN006): its keys join `/status` (AddOwnerStatus). None: left out. */
  std::optional<NodeOwnerStatus> owner_status;
};

/**
 * The node's own routes (off unless set). `dht_find` (lab only): `GET /dht/find?peer_id=…` starts a DHT lookup of
 * `peer_id` (answered at once; a found record shows in `/status` → `dht_stats.records`). pp-node sets it only with
 * PP_NODE_LAB_DHT_FIND=1: a reachable status port must not let anyone start lookups.
 */
struct NodeStatusActions {
  std::function<bool(const std::string& peer_id)> dht_find;
  /**
   * `POST /control/state` {"state":"active|draining|retiring"}: true = applied, false = refused (409). Set only on a
   * loopback status bind (core serves POST routes there alone): a reachable port must not steer the node.
   */
  std::function<bool(const std::string& state)> set_state;
};

/** `/status`: the mesh's reachability keys, the owner's words for them, the build, the addresses and the services. */
Object NodeStatusObject(const NodeStatusSnapshot& snap);

/** `/healthz`: `{"ok": running, "host_running": running}`. */
Object NodeHealthObject(bool host_running);

/** The routes `actions` sets (StatusHttpHost::routes). */
std::vector<StatusHttpRoute> NodeStatusRoutes(const NodeStatusActions& actions);

} // namespace pp::node
