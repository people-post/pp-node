#pragma once

#include "node/relay/PaymentStore.h"
#include "node/relay/PaymentWatcher.h"
#include "node/relay/RelayCalls.h"
#include "core/net/certificate/NodeRelayRecords.h"
#include "core/net/certificate/RelayLimits.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/**
 * What the relay enforces now (pp-specs NODE_RELAY_RECORDS.md § What the relay says of itself; projects/relay-payment
 * RP009, RP010): its grace period (`node.relay.grace_days`), and the limits each service it serves sets while it runs:
 * the mailbox's three an offer promises, the store's while the store is on. Thread-safe.
 */
class RelayLimitsNow {
public:
  explicit RelayLimitsNow(uint64_t grace_s) : grace_s_(grace_s) {}

  /** The mailbox's, while it runs; none: no mailbox (`limits.mailbox` reads 0s, and an offer is not checked). */
  void SetMailbox(std::optional<core::RelayMailboxLimits> mailbox);
  /** The store's, while it is on (`limits.store`); none: off. */
  void SetStore(std::optional<core::RelayStoreLimits> store);

  uint64_t GraceS() const { return grace_s_; }
  std::optional<core::RelayMailboxLimits> Mailbox() const;
  core::RelayLimits Limits() const;

private:
  const uint64_t grace_s_;
  mutable std::mutex mu_;
  std::optional<core::RelayMailboxLimits> mailbox_;
  std::optional<core::RelayStoreLimits> store_;
};

/**
 * The owner's offer on this relay (pp-specs NODE_RELAY_RECORDS.md § Offer, § Giving a relay its offer, § What the relay
 * says of itself, § The end notice; projects/relay-payment): `offers` serves the offers it holds, beside the ledger
 * networks it can read, the limits it enforces and its provider's end notice; `offer-set` takes a newer offer the
 * owner signed, and `end-set` a newer end notice. One offer per `who`; with none the relay is free. Thread-safe: its
 * calls run on workers.
 *
 * `offer-set` checks in the contract's order: the node holds its owner's key (from the claim, else the owner's
 * registration: RP002), then pp-cpp-core's ReceiveRelayOfferSet: this relay's, the owner's, to friends, `issued_at` at
 * most 5 minutes ahead, a priced one payable, not older than the held one, no limit above the relay's
 * (`invalid_request` with `body.limits`, RP010), and a priced one on a ledger network the relay can read; last, a
 * priced offer's `pay_to` account read on that ledger (RP011). `payment_unavailable` carries `body.reason`. Sent
 * again, the held offer is answered as taken. `end-set` makes the checks that apply, and refuses an end sooner than
 * the grace period after its `issued_at`.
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
    /** Reads a priced offer's `pay_to` account on its ledger (PaymentWatcher::CheckPayTo); empty: none is taken. */
    std::function<PaymentWatcher::Availability(const PaymentTarget& target)> check_pay_to;
    /** What the relay enforces now; null: the grace is 0 and an offer's limits are not checked. */
    std::shared_ptr<const RelayLimitsNow> limits;
    /** Epoch milliseconds; empty: the system clock. */
    std::function<int64_t()> clock;
  };

  RelayOffers(std::shared_ptr<PaymentStore> store, Options options);

  /** Adds `offers`, `offer-set` and `end-set` to `router`. */
  void AddCalls(RelayCallRouter& router) const;

  /** The offer in force for `who`; none: the relay is free to them. */
  std::optional<core::RelayOffer> InForce(core::RelayOfferWho who) const;

  /** The provider's end notice in force; none when it gave none, or withdrew it. */
  std::optional<core::RelayEndNotice> EndNotice() const;

private:
  struct State;
  std::shared_ptr<State> state_;
};

} // namespace pp::node::relay
