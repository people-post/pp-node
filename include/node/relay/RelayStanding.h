#pragma once

#include <cstdint>

namespace pp::node::relay {

/**
 * What the relay role says of an account now (pp-specs contracts/relay/STORE.md § Gates; projects/store DESIGN § 5):
 * the one question a service that keeps things for accounts asks it (RelayService::StandingOf).
 */
enum class RelayStanding : uint8_t {
  /** Registered and, on a priced relay, with paid time (the owner always). */
  kActive,
  /** Registered on an admission whose payment is not yet final (PAYMENT.md § Admitted before it is final). */
  kAdmitted,
  /** Not active. Whether a grace runs is the store's: only an account once kActive that keeps something gets one. */
  kNotActive,
};

} // namespace pp::node::relay
