#pragma once

#include "app/NodeDhtHelpConfig.h"
#include "app/NodeOutward.h"
#include "core/product/MeshConfig.h"
#include "core/types/ServiceEndpoints.h"
#include "common/Value.h"
#include "mesh/l4/shared/RelayAdmission.h"

#include <string>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

/**
 * What pp-node reads of its config file: `mesh`, `registration`, `data_dir`,
 * `relay.content_sha256` and `node`, the same keys the desktop app's file has, so a deployed `config.json` and every
 * `PP_NODE_*` variable keep working. The node never sees the desktop's `AppConfig`.
 *
 * pp-node's own loader reads it (LoadNodeConfig, NodeConfigLoad.h) with the app's rules, from the sections both apps'
 * files share (ConfigSectionsJson.h); node_config_test holds it to the app's loader.
 */
struct NodeConfig {
  MeshConfig mesh;
  ServiceEndpointConfig registration;
  /** `data_dir`: the node's data root; empty, a `pp-node` folder beside the app's default one. */
  std::string data_dir;
  /** `relay.content_sha256`: send `x-amz-content-sha256` on relay POST/PUT. */
  bool relay_content_sha256 = false;
  /** `node`: the optional services' sections (projects/node-relay NR001), as the file has them. */
  Object node;
  /**
   * `node.helpers` and `node.listed` (and their environment forms), as they apply (projects/home-node HN009): set by
   * OpenPpNodeDataDir, after the environment and the mesh's defaults.
   */
  NodeOutward outward;
  /**
   * `node.dht.help` and `node.dht.help_limits` (and their environment forms), as they apply: set by OpenPpNodeDataDir
   * after the capabilities are final (`help` unset follows `capabilities.dht`).
   */
  NodeDhtHelpConfig dht_help;
  /**
   * `mesh.media_relay_strangers` (`PP_NODE_MEDIA_RELAY_STRANGERS` over it): whom the media relay serves beyond the
   * devices of the relay's owner and members, `always` (unset) or `never` (ParseMediaRelayStrangers). pp-node's own key
   * in the shared `mesh` section: the file's is read by LoadNodeConfig, the environment's by OpenPpNodeDataDir.
   */
  mesh::RelayStrangers media_relay_strangers = mesh::RelayStrangers::Always;
};

} // namespace pp::node
