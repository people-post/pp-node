#pragma once

#include "node/relay/ServiceSettings.h"

#include "common/Error.h"
#include "common/Value.h"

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
