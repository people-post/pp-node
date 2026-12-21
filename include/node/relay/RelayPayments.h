#pragma once

#include "node/relay/PaymentStore.h"
#include "node/relay/PaymentWatcher.h"
#include "node/relay/RelayCalls.h"
#include "core/net/certificate/NodeRelayRecords.h"
#include "core/payment/codec/PayReference.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/** Quotes the relay keeps, all accounts together, before it answers `busy` (PAYMENT.md § The quote call: bounds). */
inline constexpr int64_t kMaxKeptQuotes = 10000;
/** References kept per account (the contract's bound). */
inline constexpr size_t kMaxQuotesPerAccount = 4;

/**
 * The relay's quotes (pp-specs PAYMENT.md § The quote call; projects/relay-payment): `pay-quote` makes an account a
 * quote under the owner's offer in force, or answers its status. A quote is made only while the watcher can read the
 * offer's ledger network, with its cursor read then (RP006); it lasts the operator's quote time and keeps what it said
 * (network, `pay_to`, amount, periods) whatever offer follows. Thread-safe: its calls run on workers.
 */
class RelayPayments {
public:
  struct Options {
    /** This relay's PeerId: the audience of signed calls. */
    std::string audience;
    /** The relay's owner (its quotes answer `free`); none: no one may ask. */
    std::optional<std::string> owner;
    /** The offer to friends in force; none or price 0: the relay is free. */
    std::function<std::optional<core::RelayOffer>()> offer;
    /** Who may ask (RelayRegistrations::CheckPayer): none when the account may, else the refusal. */
    std::function<std::optional<RelayAnswer>(const std::string& account_id, const Object& body)> check_payer;
    /**
     * The owner revoked the account here (RelayRegistrations::Revoked): its quote answers carry `"membership":
     * "revoked"` (NR008). Empty: no one is.
     */
    std::function<bool(const std::string& account_id)> revoked;
    /** How long a quote lasts (`node.relay.payment_quote_hours`). */
    int64_t quote_ms = 24LL * 60 * 60 * 1000;
    /** Epoch milliseconds; empty: the system clock. */
    std::function<int64_t()> clock;
    /** A reference's 16 random bytes; empty: the system's secure source. */
    std::function<core::PayReferenceBytes()> random;
  };

  RelayPayments(std::shared_ptr<PaymentStore> store, std::shared_ptr<PaymentWatcher> watcher, Options options);

  /** Adds `pay-quote` to `router`. */
  void AddCalls(RelayCallRouter& router) const;

  /**
   * The account's paid time while the offer in force has a price, or its admission on a payment seen and not yet
   * final when that ends later (0 for neither, or when they can't be read); none while the relay is free:
   * RelayRegistrations::SetPaidTime.
   */
  std::function<std::optional<int64_t>(const std::string& account_id)> PaidTime() const;

  /**
   * What `pay-quote` with `periods` 0 answers `account_id`, without `schema_version` and `membership` (pp-specs
   * OWNER_STATUS.md § `owner-members`); none while the relay is free, for its owner, or when it can't be read.
   */
  std::optional<Object> StatusOf(const std::string& account_id) const;

private:
  struct State;
  std::shared_ptr<State> state_;
};

} // namespace pp::node::relay
