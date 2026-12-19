#include "node/relay/RelaySettings.h"

#include <algorithm>
#include <utility>

namespace pp::node::relay {
using namespace ::pp::core;

Roe<RelaySettings> RelaySettings::Read(const Object* section, const Env& env, std::vector<std::string>* unknown) {
  RelaySettings s;
  if (auto r = ReadServiceBool("relay", section, env, "enabled", s.enabled); !r) {
    return r.error();
  }
  if (auto r = ReadServiceString("relay", section, env, "certificate", s.certificate); !r) {
    return r.error();
  }
  for (const auto& [key, out] : {std::pair<const char*, std::string*>{"payment_network", &s.payment_network},
                                 {"payment_ledger", &s.payment_ledger},
                                 {"payment_genesis", &s.payment_genesis},
                                 {"payment_networks", &s.payment_networks}}) {
    if (auto r = ReadServiceString("relay", section, env, key, *out); !r) {
      return r.error();
    }
  }
  if (auto r = ReadServiceInt("relay", section, env, "payment_quote_hours", 1, 168, s.payment_quote_hours); !r) {
    return r.error();
  }
  if (auto r = ReadServiceInt("relay", section, env, "grace_days", 0, 365, s.grace_days); !r) {
    return r.error();
  }
  if (s.payment_ledger.empty() != s.payment_genesis.empty() || s.payment_ledger.empty() != s.payment_network.empty()) {
    return Error("node.relay.payment_network, payment_ledger and payment_genesis go together: set all three, or none");
  }
  if (!s.payment_genesis.empty() && (s.payment_genesis.size() != 64 ||
                                     !std::all_of(s.payment_genesis.begin(), s.payment_genesis.end(), [](const char c) {
                                       return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                                              (c >= 'A' && c <= 'F');
                                     }))) {
    return Error("node.relay.payment_genesis must be the genesis hash in hex (64 digits)");
  }
  if (!s.payment_ledger.empty() && s.payment_ledger.find("/p2p/") == std::string::npos) {
    return Error("node.relay.payment_ledger must be a ledger node's multiaddr ending in /p2p/<PeerId>");
  }
  UnknownServiceKeys(section,
                     {"enabled", "certificate", "payment_network", "payment_ledger", "payment_genesis",
                      "payment_networks", "payment_quote_hours", "grace_days"},
                     unknown);
  return s;
}

std::string RelaySettings::Describe() const {
  if (!enabled) {
    return "off (node.relay.enabled)";
  }
  return certificate.empty() ? "on" : "on, certificate " + certificate;
}

} // namespace pp::node::relay
