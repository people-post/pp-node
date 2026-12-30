#include "app/NodeOutward.h"

#include "amp/link/AdpMultiaddr.h"
#include "amp/link/PeerId.h"
#include "app/NodeEnvOverlay.h"
#include "core/base/EnvRead.h"

#include <utility>

namespace pp::node {
namespace {

bool Given(const char* value) {
  return value != nullptr && value[0] != '\0';
}

// A helper is dialled at its address, never through another node: only a direct address is one. A list of none would
// be no helper at all, and an empty list means the default helpers, so a list with nothing direct is refused.
Roe<void> KeepDirectHelpers(std::vector<std::string>& helpers, std::vector<std::string>& warnings) {
  std::vector<std::string> direct;
  std::vector<std::string> not_direct;
  for (std::string& helper : helpers) {
    (amp::ParseAdpMultiaddr(helper) ? direct : not_direct).push_back(std::move(helper));
  }
  if (not_direct.empty()) {
    helpers = std::move(direct);
    return {};
  }
  std::string named;
  for (const std::string& helper : not_direct) {
    named += (named.empty() ? "" : ", ") + helper;
  }
  if (direct.empty()) {
    return Error("no helper (node.helpers, PP_NODE_HELPERS or PP_NODE_BOOTSTRAP_PEERS) is a direct address "
                 "(/ip4|ip6|dns/<host>/udp/<port>/adp/<version>/p2p/<PeerId>); a helper is dialled there, never "
                 "through a relay: " + named);
  }
  warnings.push_back("not used as helpers, not direct addresses (/ip4|ip6|dns/<host>/udp/<port>/adp/<version>/p2p/"
                     "<PeerId>; a helper is dialled there, never through a relay): " + named);
  helpers = std::move(direct);
  return {};
}

} // namespace

const char* HelpersFromKey(const NodeOutward::HelpersFrom from) {
  switch (from) {
    case NodeOutward::HelpersFrom::Default:
      return "default";
    case NodeOutward::HelpersFrom::Set:
      return "set";
    case NodeOutward::HelpersFrom::None:
      return "none";
  }
  return "default";
}

Roe<NodeOutwardAsk> ReadNodeOutwardAsk(const Object& node_section, const char* helpers_env, const char* listed_env) {
  NodeOutwardAsk ask;
  if (Given(helpers_env)) {
    const std::vector<std::string> named = ParsePpNodeBootstrapPeersCsv(helpers_env);
    // `none` says no helpers; an empty variable says nothing (compose files pass empty ones).
    ask.helpers = named.size() == 1 && named.front() == "none" ? std::vector<std::string>{} : named;
  } else if (node_section.contains("helpers")) {
    const Array* list = node_section.getArray("helpers");
    if (list == nullptr) {
      return Error("node.helpers must be an array of multiaddrs ([] for none)");
    }
    std::vector<std::string> named;
    for (const Value& entry : list->elements) {
      auto text = asString(entry);
      if (!text) {
        return Error("node.helpers must be an array of multiaddrs ([] for none)");
      }
      named.push_back(std::move(*text));
    }
    ask.helpers = std::move(named);
  }
  if (Given(listed_env)) {
    const auto parsed = ::pp::core::ParseBoolEnv(listed_env);
    if (!parsed) {
      return Error(std::string("PP_NODE_LISTED must be true or false, not '") + listed_env + "'");
    }
    ask.listed = *parsed;
  } else if (node_section.contains("listed")) {
    const auto listed = node_section.getIf<bool>("listed");
    if (!listed) {
      return Error("node.listed must be true or false");
    }
    ask.listed = *listed;
  }
  return ask;
}

Roe<NodeOutward> ApplyNodeOutward(const NodeOutwardAsk& ask, MeshConfig& mesh, const bool old_publish_set,
                                  std::vector<std::string>& warnings) {
  NodeOutward outward;
  if (ask.helpers) {
    if (!mesh.bootstrap_peers.empty()) {
      warnings.push_back(
          "node.helpers (PP_NODE_HELPERS) is set, so mesh.bootstrap_peers (PP_NODE_BOOTSTRAP_PEERS) is "
          "not used: the helpers are the seeds");
    }
    mesh.bootstrap_peers = *ask.helpers;
    outward.helpers_from = ask.helpers->empty() ? NodeOutward::HelpersFrom::None : NodeOutward::HelpersFrom::Set;
  } else {
    // The old name: a list replaces the default, and an empty one keeps it (as since release 1).
    outward.helpers_from =
        mesh.bootstrap_peers.empty() ? NodeOutward::HelpersFrom::Default : NodeOutward::HelpersFrom::Set;
  }
  if (outward.helpers_from == NodeOutward::HelpersFrom::Set) {
    if (auto kept = KeepDirectHelpers(mesh.bootstrap_peers, warnings); !kept) {
      return kept.error();
    }
  }
  if (ask.listed) {
    if (!*ask.listed && mesh.capabilities.dht) {
      return Error(
          "node.listed (PP_NODE_LISTED) is off and capabilities.dht (PP_NODE_CAP_DHT) is on: a DHT record "
          "would list the node; turn one of them the other way");
    }
    if (old_publish_set) {
      warnings.push_back(
          "node.listed (PP_NODE_LISTED) is set, so mesh.mesh_publish (PP_NODE_MESH_PUBLISH) is not used");
    }
    mesh.mesh_publish = *ask.listed;
    outward.listed_set = true;
  } else {
    outward.listed_set = old_publish_set;
  }
  outward.listed = mesh.mesh_publish;
  return outward;
}

void FinishNodeOutward(NodeOutward& outward, MeshConfig& mesh) {
  if (outward.helpers_from == NodeOutward::HelpersFrom::None) {
    mesh.bootstrap_peers.clear();
  }
  outward.helpers = mesh.bootstrap_peers;
}

std::vector<std::string> HelperPeerIds(const NodeOutward& outward) {
  std::vector<std::string> ids;
  for (const std::string& helper : outward.helpers) {
    std::string id = amp::PeerIdFromMultiaddr(helper);
    if (!id.empty()) {
      ids.push_back(std::move(id));
    }
  }
  return ids;
}

} // namespace pp::node
