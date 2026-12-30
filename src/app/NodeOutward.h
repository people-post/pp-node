#pragma once

#include "common/Error.h"
#include "common/Value.h"
#include "core/product/MeshConfig.h"

#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

/**
 * The node's two settings for what it does outward on its own (projects/home-node HN009; pp-specs node-services
 * NS018). Everything the node does outward derives from them.
 *
 * - **Helpers:** the public nodes it may use to look others up, to have its reach checked from outside, and to park
 *   on when it cannot be dialled. They are the mesh's configured seeds, its hop policy and its query peers, and no
 *   other node is any of those.
 * - **Listed:** whether it publishes its directory row (and its heartbeat where that is on, and a DHT record where the
 *   DHT is on).
 */
struct NodeOutward {
  enum class HelpersFrom {
    /** Not set: the build's default list (on a production build, the organisation's seeds). */
    Default,
    /** Set by the operator (`node.helpers`, `PP_NODE_HELPERS`, or the old `mesh.bootstrap_peers`). */
    Set,
    /** Set empty (`[]`, `PP_NODE_HELPERS=none`), or set with no usable direct address: no helpers. */
    None,
  };
  HelpersFrom helpers_from = HelpersFrom::Default;
  /** The helpers in effect (ADP multiaddrs), as the mesh is given them. */
  std::vector<std::string> helpers;
  bool listed = false;
  /** Listed was set (`node.listed`, `PP_NODE_LISTED`, or the old `mesh.mesh_publish` / `PP_NODE_MESH_PUBLISH`). */
  bool listed_set = false;
  /** What was set and is not in effect, for the start to log at ERROR (a helper list with no usable entry). */
  std::vector<std::string> errors;
};

/** `default`, `set`, `none`: the status's `helpers.source`. */
const char* HelpersFromKey(NodeOutward::HelpersFrom from);

/** What the file's `node` section and the environment say, before they are applied. */
struct NodeOutwardAsk {
  /** `node.helpers` (an array), else `PP_NODE_HELPERS` (comma-separated, or `none`); unset when neither is. */
  std::optional<std::vector<std::string>> helpers;
  /** `PP_NODE_LISTED`, else `node.listed`; unset when neither is. */
  std::optional<bool> listed;
};

/**
 * Reads the ask: the environment over the file, as for every `PP_NODE_*` setting. `helpers_env` and `listed_env` are
 * the variables' values (null or empty: not set). An error names a value that is not of its form: `node.helpers` not
 * an array of strings, `node.listed` not a bool, `PP_NODE_LISTED` not a bool form.
 */
Roe<NodeOutwardAsk> ReadNodeOutwardAsk(const Object& node_section, const char* helpers_env, const char* listed_env);

/**
 * Applies the ask over `mesh`, which already holds the old names (`bootstrap_peers`, `mesh_publish`) from the file and
 * the environment, before NormalizeMeshConfig. Helpers set replace `bootstrap_peers`; listed set replaces
 * `mesh_publish`. Refuses listed set off with the DHT on (its DHT record would list the node), naming both settings.
 * `warnings` gets one line for each new name that replaces an old one also set (`old_publish_set`: the environment's
 * PP_NODE_MESH_PUBLISH was given).
 */
Roe<NodeOutward> ApplyNodeOutward(const NodeOutwardAsk& ask, MeshConfig& mesh, bool old_publish_set,
                                  std::vector<std::string>& warnings);

/**
 * After NormalizeMeshConfig (which puts the build's default list in an empty `bootstrap_peers`): no helpers clears the
 * list again, and the helpers in effect are recorded.
 */
void FinishNodeOutward(NodeOutward& outward, MeshConfig& mesh);

/** The helpers' PeerIds, in order (the mesh's query peers for a node: no other node is asked). */
std::vector<std::string> HelperPeerIds(const NodeOutward& outward);

} // namespace pp::node
