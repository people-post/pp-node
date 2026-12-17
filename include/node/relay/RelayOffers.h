#pragma once

#include "node/relay/PaymentStore.h"
#include "node/relay/RelayCalls.h"
#include "core/net/certificate/NodeRelayRecords.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/**
 * The owner's offer on this relay (pp-specs NODE_RELAY_RECORDS.md § Offer, § Giving a relay its offer;
 * projects/relay-payment): `offers` serves the offers it holds, `offer-set` takes a newer one the owner signed. One
 * offer per `who`; with none the relay is free. Thread-safe: its calls run on workers.
 *
 * `offer-set` checks in the contract's order: the node holds its owner's key (from the claim, else the owner's
 * registration: RP002), then pp-cpp-core's ReceiveRelayOfferSet: this relay's, the owner's, to friends, `issued_at` at
 * most 5 minutes ahead, a priced one payable, not older than the held one, and a priced one on a ledger network the
 * relay can read (`payment_unavailable` otherwise). Sent again, the held offer is answered as taken.
 */
class RelayOffers {
public:
  struct Options {
    /** This relay's id and owner, from its certificate; no owner: no offer is taken. */
    core::RelayId relay_id;
    std::optional<std::string> owner;
    /** The owner's key (typed, base64) as the node holds it; none: no offer is taken. */
    std::function<std::optional<std::string>()> owner_key;
    /**
     * The ledger networks the relay can read (the ids of its network cards and settings, RP003); a priced offer on
     * another is refused (`payment_unavailable`). Empty: none.
     */
    std::function<std::vector<std::string>()> known_networks;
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
