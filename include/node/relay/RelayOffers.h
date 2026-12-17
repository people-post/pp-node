#pragma once

#include "node/relay/PaymentStore.h"
#include "node/relay/RelayCalls.h"
#include "core/net/certificate/NodeRelayRecords.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/** How far ahead of the relay's clock an offer's `issued_at` may be (NODE_RELAY_RECORDS.md § Giving a relay its offer). */
inline constexpr int64_t kOfferClockSkewMs = 5 * 60 * 1000;

/**
 * The owner's offer on this relay (pp-specs NODE_RELAY_RECORDS.md § Offer, § Giving a relay its offer;
 * projects/relay-payment): `offers` serves the offers it holds, `offer-set` takes a newer one the owner signed. One
 * offer per `who`; with none the relay is free. Thread-safe: its calls run on workers.
 *
 * An offer is taken when it is this relay's, its provider is the owner, its signature verifies under the owner's key
 * as the node holds it (from the claim, else the owner's registration: RP002), its `issued_at` is at most 5 minutes
 * ahead and later than the held one's for its `who`. Sent again, the held offer is answered as taken. Offers to anyone
 * are not taken yet, nor offers with a price (PHASES step 3).
 */
class RelayOffers {
public:
  struct Options {
    /** This relay's id and owner, from its certificate; none: no offer is taken. */
    std::string relay_id;
    std::optional<std::string> owner;
    /** The owner's key (typed, base64) as the node holds it; none: no offer is taken. */
    std::function<std::optional<std::string>()> owner_key;
    /** Epoch milliseconds; empty: the system clock. */
    std::function<int64_t()> clock;
  };

  RelayOffers(std::shared_ptr<PaymentStore> store, Options options);

  /** Adds `offers` and `offer-set` to `router`. */
  void AddCalls(RelayCallRouter& router) const;

  /** The offer in force for `who`; none: the relay is free to them. */
  std::optional<core::RelayOffer> InForce(core::RelayOfferWho who) const;

private:
  struct State;
  std::shared_ptr<State> state_;
};

} // namespace pp::node::relay
