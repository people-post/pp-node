#pragma once

#include "node/relay/RelayCalls.h"
#include "node/relay/RelayRegistrations.h"
#include "node/relay/RelaySignedCall.h"
#include "node/relay/RelayStanding.h"
#include "node/store/StoreDb.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include "node/Names.h"

namespace pp::node::store {
using namespace ::pp::core;

/**
 * What the store's signed calls (RelayStore) and signed opens (StoreEndpoint) share (pp-specs STORE.md § Gates): the
 * signed call checked in PROTOCOL.md's order with the account's key (its registration's, or the one kept for its
 * grace), then its standing settled. Thread-safe.
 */
class StoreGate {
public:
  struct Deps {
    std::shared_ptr<StoreDb> db;
    relay::RelayRegistrations registrations;
    /** The relay role's word on an account (RelayService::StandingOf). */
    std::function<relay::RelayStanding(const std::string& account_id)> standing;
    /** The relay's PeerId: the audience of signed calls. */
    std::string audience;
    std::optional<std::string> owner;
    /** Epoch milliseconds; empty: the store's clock. */
    std::function<int64_t()> clock;
  };

  explicit StoreGate(Deps deps) : deps_(std::move(deps)) {}

  /** Who a checked call came from, and the account's standing now (active or in grace; gone is refused). */
  struct Caller {
    std::string account;
    AccountStanding standing;
    bool InGrace() const { return standing.kind == AccountStanding::Kind::kGrace; }
  };
  /** The signed call's check, then the account's standing (gone: `not_registered`); the refusal when either fails. */
  std::variant<Caller, relay::RelayAnswer> Check(const relay::SignedCallSpec& spec, const Object& body) const;

  int64_t Now() const { return deps_.clock ? deps_.clock() : deps_.db->Now(); }
  bool IsOwner(const std::string& account) const { return deps_.owner && *deps_.owner == account; }
  StoreDb& Db() const { return *deps_.db; }

private:
  /** The registration's key, or the one kept for the account's grace. */
  relay::CallerKey Keys() const;

  Deps deps_;
};

/** A store refusal (STORE.md § Refusals): its status, its code, `{error}` and whatever else the body says. */
relay::RelayAnswer StoreRefusal(const char* code, int status, Object body = {});
/** `store_unavailable` with its reason (`relayed`, `full`, `disk`, `off`). */
relay::RelayAnswer StoreUnavailable(const char* reason);
/** The store failed (500). */
relay::RelayAnswer StoreFailed(const std::string& what);

} // namespace pp::node::store
