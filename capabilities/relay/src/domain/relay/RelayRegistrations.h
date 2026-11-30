#pragma once

#include "domain/relay/RegistrationStore.h"
#include "domain/relay/RelayCalls.h"
#include "domain/relay/RelaySignedCall.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include "common/PbrCompat.h"

namespace pbr::relay {

/** A registration lasts this long, renewed by registering again (the HTTPS relay's). */
inline constexpr int64_t kRegistrationLifetimeMs = 90LL * 24 * 60 * 60 * 1000;
/** A `register_start` challenge lasts this long. */
inline constexpr int64_t kChallengeLifetimeMs = 5 * 60 * 1000;
/** An account card larger than this is refused (`account_card_too_large`, the HTTPS relay's bound). */
inline constexpr size_t kMaxAccountCardBytes = 64 * 1024;

/**
 * Who is registered at this relay, and the calls that change it (pp-specs contracts/relay; projects/node-relay NR008):
 * `register_start`, `register`, `revoke`, the owner's `invite-revoke`, and `account_card` (an account's keys and card,
 * as the HTTPS relay's `users/by-account`). The owner (its certificate's `owner`) registers without an invite; every
 * other account with one the owner signed. Services the relay serves check their callers through Keys() and ask
 * TakesMail. Thread-safe: its calls run on workers.
 */
class RelayRegistrations {
public:
  struct Options {
    /** This relay's PeerId: the audience of signed calls. */
    std::string audience;
    /** Its relay id and owner, from its certificate; none: nobody can register (no certificate, or no owner named). */
    std::string relay_id;
    std::optional<std::string> owner;
    /** Epoch milliseconds; empty: the system clock. */
    std::function<int64_t()> clock;
  };

  RelayRegistrations(std::shared_ptr<RegistrationStore> store, Options options);

  /** Adds `register_start`, `register`, `revoke`, `invite-revoke` and `account_card` to `router`. */
  void AddCalls(RelayCallRouter& router) const;

  /**
   * The key a registered account's calls are checked with; `not_registered` or `registration_expired` otherwise
   * (CheckSignedCall's caller key). It shares this object's state.
   */
  CallerKey Keys() const;
  /** The account is registered and may get new mail (not collect-only since the owner revoked its invite). */
  bool TakesMail(const std::string& account_id) const;
  /** The account's registration while it holds. */
  std::optional<Registration> Find(const std::string& account_id) const;

  /** Told when the owner revokes an invite: the invitee, and whether its waiting mail goes now. */
  using OnInviteRevoked = std::function<void(const std::string& invitee, bool delete_mail)>;
  void SetOnInviteRevoked(OnInviteRevoked on_revoked);

private:
  struct State;
  std::shared_ptr<State> state_;
};

} // namespace pbr::relay
