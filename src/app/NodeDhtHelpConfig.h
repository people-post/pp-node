#pragma once

#include "common/Error.h"
#include "common/Value.h"
#include "mesh/dht/DhtTypes.h"

#include <functional>
#include <optional>
#include "node/Names.h"

namespace pp::node {

/**
 * The node's settings for walking in the DHT for askers (pp-cpp-mesh docs/DHT.md § 8.2, § 8.3), from the file's
 * `node.dht` section and the environment, as the node product applies them.
 *
 * - `node.dht.help` (`PP_NODE_DHT_HELP`): walk for askers. Unset, it follows `capabilities.dht`: a node that takes
 *   part helps. Only a node that takes part helps, whatever this says.
 * - `node.dht.help_limits.<field>` (`PP_NODE_DHT_HELP_<FIELD>`): the helper's limits, each a count; unset keeps the
 *   mesh's starting value. `in_flight` and `per_minute` (the helper's), `asker_in_flight` and `asker_per_minute` are
 *   at least 1 (to stop helping, `help` false). `strangers_in_flight`, `strangers_per_minute` and `network_in_flight`
 *   may be 0: helping then serves known askers only. Each is held within the one above it (strangers within the
 *   helper's, the network within the strangers', an asker within the helper's): an unset one is lowered to fit, a
 *   set one that does not fit is refused.
 */
struct NodeDhtHelpConfig {
  bool help = false;
  mesh::DhtHelpLimits limits{};
};

/** Reads an environment variable: its value, or null when it is not set. */
using EnvLookup = std::function<const char*(const char* name)>;

/**
 * The settings from `node_section` (the file's `node`) and the environment over it, as every `PP_NODE_*` setting:
 * `dht_on` is `capabilities.dht` as it applies (the default for `help`). An error names the setting that is not of its
 * form or breaks the limits' order, and says how to fix it.
 */
Roe<NodeDhtHelpConfig> ReadNodeDhtHelpConfig(const Object& node_section, const EnvLookup& env, bool dht_on);

/** The limits are in order and in range (as ReadNodeDhtHelpConfig refuses them): "" when they are, else why not. */
std::string NodeDhtHelpLimitsProblem(const mesh::DhtHelpLimits& limits);

} // namespace pp::node
