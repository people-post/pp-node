#include "app/NodeReach.h"

#include "app/NodeOwnerStatus.h"
#include "app/NodeParties.h"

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
  ReachFacts facts;
  facts.path = std::string(path);
  facts.reason = std::string(reason);
  return ReachWordsFor(facts);
}

ReachFacts ReachFactsFrom(const Object& reach) {
  ReachFacts facts;
  facts.path = reach.getString("path").value_or("");
  facts.reason = reach.getString("reason").value_or("");
  facts.basis = reach.getString("basis").value_or("");
  facts.evidence_at_ms = reach.getIf<int64_t>("evidence_at_ms").value_or(0);
  facts.mapping = reach.getString("mapping").value_or("");
  facts.address = reach.getString("address").value_or("");
  facts.unverified_mapping = reach.getString("unverified_mapping").value_or("");
  return facts;
}

ReachWords ReachWordsFor(const ReachFacts& facts) {
  ReachWords words;
  if (!facts.mapping.empty()) { // HN010: a mapped port, verified or not
    const bool verified = facts.unverified_mapping.empty();
    const int port = AddressPort(verified ? facts.address : facts.unverified_mapping);
    if (port > 0 && (facts.path == "mapped" || !verified)) {
      words.router = "Your router keeps port " + std::to_string(port) + " open for this node (" +
                     MappingProtocolWords(facts.mapping) + ")" +
                     (verified ? "." : "; mapped, not checked: nobody has come in through it yet.") +
                     " Anyone on the internet can try that port; the node answers only its own protocol.";
    }
  }
  if (facts.path == "direct" || facts.path == "mapped") {
    words.answer = "direct";
    if (facts.basis == "configured") { // HR008 trusts the operator's address; the page says what it rests on
      words.text = "Reachable directly, at the address you configured.";
      words.reason = facts.evidence_at_ms > 0 ? "No public node checks it; last reached from outside at " +
                                                    UtcMinuteWords(facts.evidence_at_ms) + "."
                                              : "No public node checks it; not reached from outside yet.";
    } else {
      words.text = "Reachable directly.";
    }
    return words;
  }
  if (facts.path == "relayed") {
    words.answer = "public_node";
    words.text = "Reachable through a public node.";
  } else if (facts.path == "unreachable") {
    words.answer = "not_reachable";
    words.text = "Not reachable.";
  } else if (facts.reason == "no_inbound_seen") { // no helper and no address: nobody checked (HN010)
    words.answer = "not_known";
    words.text = "Not known yet:";
    words.reason = "nobody has reached this node from outside your network since it started.";
    words.to_try = "Open the app from a phone off your Wi-Fi.";
    return words;
  } else {
    words.answer = "checking";
    words.text = "Checking how the node can be reached.";
    return words;
  }
  if (const ReasonWords* known = FindReason(facts.reason)) {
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

std::optional<uint16_t> AmpUdpPortFor(const int configured) {
  if (configured <= 0) {
    return uint16_t{0};
  }
  if (configured > 65535) {
    return std::nullopt;
  }
  return static_cast<uint16_t>(configured);
}

} // namespace pp::node
