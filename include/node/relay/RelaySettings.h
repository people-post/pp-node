#pragma once

#include "node/relay/ServiceSettings.h"

#include "common/Error.h"
#include "common/Value.h"

#include <cstdint>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/**
 * The relay role's settings (projects/node-services SV007): the node config's `node.relay` section, each key with a
 * `PP_NODE_RELAY_<KEY>` override (environment over file). Tier-free: the same keys whichever build has the role. Off
 * until enabled (Hongwei, 2026-11-27): a node never serves accounts unasked. Each service the relay serves has its own
 * section (`node.mailbox`, …).
 */
struct RelaySettings {
  /** `enabled` / PP_NODE_RELAY_ENABLED: this node is a relay. */
  bool enabled = false;
  /**
   * `certificate` / PP_NODE_RELAY_CERTIFICATE: the file holding the relay's certificate (version 2, the Amp binding;
   * standard base64, pp-specs contracts/relay/CERTIFICATE_V2.md), made by the relay's operator set. Empty: the one
   * `pp-node operator install` put in `<profile dir>/relay/relay.cert`, if any; else none yet, so the relay cannot
   * prove who it is (`relay_identity` answers `relay_identity_unavailable`).
   */
  std::string certificate;

  /**
   * Paying the relay (projects/relay-payment RP003). `payment_network` / PP_NODE_RELAY_PAYMENT_NETWORK: a ledger
   * network's id; `payment_ledger` / PP_NODE_RELAY_PAYMENT_LEDGER: a node of it to read (a multiaddr ending in
   * /p2p/<PeerId>); `payment_genesis` / PP_NODE_RELAY_PAYMENT_GENESIS: its genesis hash (64 hex digits). Together they
   * stand for a network card, and win over the folder's card for that network; set all three or none.
   */
  std::string payment_network;
  std::string payment_ledger;
  std::string payment_genesis;
  /**
   * `payment_networks` / PP_NODE_RELAY_PAYMENT_NETWORKS: the folder of ledger network cards (pp-ledger's
   * `pp-ledger-network-card`, one file each), put there by a package or an operator. Empty: `<profile dir>/networks`.
   */
  std::string payment_networks;
  /** `payment_quote_hours` / PP_NODE_RELAY_PAYMENT_QUOTE_HOURS: how long a quote lasts, 1 to 168. */
  int64_t payment_quote_hours = 24;
  /**
   * `grace_days` / PP_NODE_RELAY_GRACE_DAYS, 0 to 365: the grace after an account's standing ends, in which it can still
   * take out what the relay keeps for it, and the shortest end notice its provider may give (projects/store DESIGN § 9;
   * `limits.grace_s` in `offers`). The relay's, whether or not its store is on.
   */
  int64_t grace_days = 30;

  using Env = SettingsEnv;

  /**
   * Reads `section` (null: none written) and the environment. A value of the wrong type is an error naming the key,
   * so a typo never quietly keeps the default; keys it does not know go to `unknown`.
   */
  static Roe<RelaySettings> Read(const Object* section, const Env& env, std::vector<std::string>* unknown = nullptr);

  /** "on, certificate <path>" / "on" / "off (node.relay.enabled)" (for the start log). */
  std::string Describe() const;
};

} // namespace pp::node::relay
