#pragma once

#include "node/relay/RelayCalls.h"
#include "node/relay/RelayRegistrations.h"
#include "node/relay/RelayStanding.h"
#include "node/store/StoreDb.h"

#include "core/net/RelayStore.h"
#include "core/net/certificate/RelayLimits.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include "node/Names.h"

namespace pp::node::store {
using namespace ::pp::core;

/** Who may hold with `read: anyone` (`node.store.anyone_by`, DESIGN § 6). */
enum class AnyoneBy : uint8_t {
  kNobody,
  kOwner,
  kAccounts,
};

/** "nobody", "owner", "accounts". */
std::string_view AnyoneByName(AnyoneBy anyone_by);

/**
 * The store's limits as `offers` reports them to anyone (`limits.store`; relay-payment RP009): an account's, with the
 * values in force (a blob bound of 0 reads as the quota). The node's budget, the reserve and the strangers' caps are
 * the operator's and not reported.
 */
core::RelayStoreLimits OfferedStoreLimits(const StoreLimits& limits, AnyoneBy anyone_by);

/**
 * The store's calls on the relay protocol (pp-specs contracts/relay/STORE.md § On the relay protocol; projects/store
 * ST007): `store-hold`, `store-release`, `store-list` (signed by the account, for the relay's PeerId) and the unsigned
 * `store-report`. Each signed call is checked in PROTOCOL.md's order, then the account's standing settled (STORE.md
 * § Gates: gone is `not_registered`; in grace it may only shorten, release and list), then the store. A hold whose
 * blob the node lacks moves bytes next, so it is taken only on a direct or punched link (ST012: else
 * `store_unavailable` `relayed`). An account signs with its registration's key, or, once that has ended, with the key
 * the store kept for its grace. Thread-safe: its calls run on workers.
 */
class RelayStore {
public:
  struct Deps {
    std::shared_ptr<StoreDb> db;
    relay::RelayRegistrations registrations;
    /** The relay role's word on an account (RelayService::StandingOf). */
    std::function<relay::RelayStanding(const std::string& account_id)> standing;
    /** The relay's PeerId: the audience of signed calls. */
    std::string audience;
    /** The relay's owner (the owner's quota, `anyone_by` `owner`); none without one. */
    std::optional<std::string> owner;
    AnyoneBy anyone_by = AnyoneBy::kNobody;
    /** Whether the link a call came on is direct or punched (ST012); empty: every link is. */
    std::function<bool(pp::amp::LinkHandle link)> direct;
    /** Fills what the service knows of `usage` (`reach`, `reach_checked_at`, `ends_at`); may be empty. */
    std::function<void(StoreUsage& usage)> fill_usage;
    /** Epoch milliseconds; empty: the store's clock. */
    std::function<int64_t()> clock;
  };

  explicit RelayStore(Deps deps);

  /** Adds the calls to `router` (before the relay serves). */
  void AddTo(relay::RelayCallRouter& router) const;

  /**
   * Follows the owner's invite revokes (NODE_RELAY_RECORDS.md § Revoke): `delete_mail` 1 ends the invitee's holds and
   * its grace at once (a purge); with 0 the registration turns collect-only, which the relay calls not active, so the
   * account's grace starts when it is next settled.
   */
  void FollowRevokes() const;

private:
  struct State;
  std::shared_ptr<State> state_;
};

} // namespace pp::node::store
