#include "app/NodeReach.h"

#include <utility>

namespace pp::node {
namespace {

struct ReasonWords {
  std::string_view key;
  std::string_view reason;
  std::string_view to_try;
};

// One sentence per pp-cpp-mesh ReachReason (HR003), and one thing to try.
constexpr ReasonWords kReasons[] = {
    {"no_router_protocol", "The home router answered no request to open a port (PCP, NAT-PMP or UPnP).",
     "Turn on UPnP or NAT-PMP in the router's settings; the node tries again within 30 minutes."},
    {"mapping_refused", "The home router refused to open a port for the node.",
     "Allow port mapping (UPnP) for the node in the router's settings, or forward its port by hand and set that "
     "address."},
    {"double_nat", "There are two routers between the node and the internet, and the outer one can't be asked.",
     "Connect the node to the outer router, or put the inner one in bridge mode."},
    {"carrier_nat", "The internet provider shares one public address among many homes (carrier NAT).",
     "Ask the provider for a public IPv4 address, or for IPv6."},
    {"no_public_node", "No public node would hold a place for the node.",
     "Check that the node reaches the internet; it asks again every few seconds."},
    {"probe_unanswered", "No node answered the node's reachability check.",
     "Check the node's internet connection, and that the network lets UDP out."},
    {"forward_unverified", "A port forwarded by hand can't be checked from inside without its outside address.",
     "If you forwarded a port, set the outside address (mesh.advertise_multiaddrs or PP_NODE_ADVERTISE_MULTIADDRS)."},
};

const ReasonWords* FindReason(const std::string_view key) {
  for (const ReasonWords& words : kReasons) {
    if (words.key == key) {
      return &words;
    }
  }
  return nullptr;
}

} // namespace

bool MediaRelayServesOn(const bool configured, const std::string_view path) {
  return configured && path != "relayed";
}

ReachWords ReachWordsFor(const std::string_view path, const std::string_view reason) {
  ReachWords words;
  if (path == "direct" || path == "mapped") {
    words.answer = "direct";
    words.text = "Reachable directly.";
    return words;
  }
  if (path == "relayed") {
    words.answer = "public_node";
    words.text = "Reachable through a public node.";
  } else if (path == "unreachable") {
    words.answer = "not_reachable";
    words.text = "Not reachable.";
  } else {
    words.answer = "checking";
    words.text = "Checking how the node can be reached.";
    return words;
  }
  if (const ReasonWords* known = FindReason(reason)) {
    words.reason = known->reason;
    words.to_try = known->to_try;
  } else if (words.answer == "not_reachable") {
    words.to_try = "Check the node's internet connection.";
  }
  return words;
}

mesh::MeshHopPolicy NodeHopPolicy(const std::vector<mesh::MeshSeed>& seeds) {
  mesh::MeshHopPolicy policy;
  for (const mesh::MeshSeed& seed : seeds) {
    if (seed.peer_id.empty() || seed.origin != mesh::MeshSeedOrigin::Configured) {
      continue; // a node the directory listed is not one the operator named (HN009)
    }
    mesh::MeshHopCandidate hop;
    hop.peer_id = seed.peer_id;
    hop.multiaddr = seed.multiaddr;
    hop.roles = mesh::kReachRoleSeed | mesh::kReachRoleRendezvous | mesh::kReachRoleIntroducer;
    policy.candidates.push_back(std::move(hop));
  }
  return policy;
}

} // namespace pp::node
