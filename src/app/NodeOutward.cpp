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

constexpr const char* kDirectForm = "/ip4|ip6|dns/<host>/udp/<port>/adp/<version>/p2p/<PeerId>";

// A helper is dialled at its address, never through another node: only a usable direct address is one. The others are
// not used, each named with the parser's reason. A list with none left runs with no helpers (an empty list would mean
// the default ones) and says so at ERROR: the node keeps serving at its own address, as it did with such a list.
bool KeepDirectHelpers(std::vector<std::string>& helpers, std::vector<std::string>& warnings,
                       std::vector<std::string>& errors) {
  std::vector<std::string> direct;
  std::string named;
  for (std::string& helper : helpers) {
    if (auto parsed = amp::ParseAdpMultiaddr(helper); parsed) {
      direct.push_back(std::move(helper));
    } else {
      named += (named.empty() ? "" : "; ") + helper + " (" + parsed.error().message + ")";
    }
  }
  helpers = std::move(direct);
  if (named.empty()) {
    return true;
  }
  if (helpers.empty()) {
    errors.push_back(std::string("no helper (node.helpers, PP_NODE_HELPERS or PP_NODE_BOOTSTRAP_PEERS) is a usable "
                                 "direct address (") +
                     kDirectForm +
                     "; a helper is dialled there, never through a relay), so the node runs with no helpers: name a "
                     "relay it parks on by the relay's own address, give `none` for no helpers, or leave it unset for "
                     "the default ones. Not used: " +
                     named);
    return false;
  }
  warnings.push_back(std::string("not used as helpers, not usable direct addresses (") + kDirectForm +
                     "; a helper is dialled there, never through a relay): " + named);
  return true;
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
  if (outward.helpers_from == NodeOutward::HelpersFrom::Set &&
      !KeepDirectHelpers(mesh.bootstrap_peers, warnings, outward.errors)) {
    outward.helpers_from = NodeOutward::HelpersFrom::None;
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
