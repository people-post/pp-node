#pragma once

#include "node/relay/RegistrationStore.h"
#include "node/relay/RelayCalls.h"
#include "node/relay/RelaySignedCall.h"
#include "core/net/certificate/ProviderReceipt.h"
#include "core/net/certificate/RelayCertificate.h"
#include "core/net/certificate/RelayOwnership.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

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
 * other account with one the owner signed, once: a member (a registration that holds, not revoked, admitted under the
 * current owner) renews and registers again without one, 90 days at a time (NR008). One that lapsed is invited again. Services the relay serves check their callers through Keys() and ask
 * TakesMail. Thread-safe: its calls run on workers.
 *
 * The relay is its owner's registrar (pp-specs PROVIDER_RECEIPT.md, node-services NS016): when it can sign for its
 * owner, `register` also answers a provider receipt (7 days, signed with the relay's certified signing key), `receipt`
 * renews it, and the owner's `invite-revoke` also issues the provider receipt revoke for the invitee. It can sign when
 * it has a certificate naming its owner and certifying the key it signs with, and the owner's card (registered here)
 * lists the relay in `owned_relays`: ownership both ways. Otherwise it answers as before (the contract's transition,
 * option C: no `receipt` in the answer).
 *
 * As a service of its owner it checks receipts where the relay protocol takes them (§ Calls): `register` admits an
 * account with a receipt in place of an invite (signed by the owner's key, or by this relay), and `receipt-revoke`
 * takes the owner's revokes from anyone. The registration that admits stays what every other call checks.
 */
class RelayRegistrations {
public:
  struct Options {
    /** This relay's PeerId: the audience of signed calls. */
    std::string audience;
    /** Its relay id and owner, from its certificate; none: nobody can register (no certificate, or no owner named). */
    std::string relay_id;
    std::optional<std::string> owner;
    /**
     * Since when the owner owns the relay, by the relay's clock (RelayOwnerSince); a member admitted before it needs
     * the owner's invite again.
     */
    int64_t owner_since_ms = 0;
    /** Epoch milliseconds; empty: the system clock. */
    std::function<int64_t()> clock;
    /** Its certificate (accepted at start); null: none, so it issues no receipts. */
    std::shared_ptr<const core::RelayCertificate> certificate;
    /**
     * Signs with the relay's signing key, the one its certificate certifies (ReadRelaySigningKey); empty: it issues no
     * receipts and no receipt revokes.
     */
    core::ProviderBytesSigner sign;
  };

  RelayRegistrations(std::shared_ptr<RegistrationStore> store, Options options);

  /**
   * Adds `register_start`, `register`, `revoke`, `invite-revoke`, `receipt`, `receipt-revoke` and `account_card` to
   * `router`.
   */
  void AddCalls(RelayCallRouter& router) const;

  /**
   * The key a registered account's calls are checked with; `not_registered` or `registration_expired` otherwise
   * (CheckSignedCall's caller key). It shares this object's state.
   */
  CallerKey Keys() const;
  /** The account is registered and may get new mail: a member, not revoked (Revoked). */
  bool TakesMail(const std::string& account_id) const;
  /**
   * The account is registered here but revoked (NR008): the owner revoked it (collect-only, or a receipt revoke held
   * for it), or the relay admitted it before its owner owned the relay. Its waiting mail is still served. Calls
   * that serve it say so with `"membership": "revoked"` (NR008).
   */
  bool Revoked(const std::string& account_id) const;
  /** The account's registration while it holds. */
  std::optional<Registration> Find(const std::string& account_id) const;
  /** The devices of the accounts whose registrations hold (HeldDevices), as read at one time. */
  struct HeldDeviceSet {
    /** Sorted, each once. */
    std::vector<std::string> peer_ids;
    /** Changes() when the read began. */
    uint64_t changes = 0;
    /** The earliest end of a registration read in (epoch ms); 0: none. Past it, the set is read again. */
    int64_t until_ms = 0;
  };
  /**
   * The PeerIds of the devices on the cards of the owner and the members whose registrations hold, not revoked: the
   * cards as registered (each checked then, so at most kMaxAccountCardDevices of a card are taken). A registration
   * without a card adds none. Admission is the owner's act (its own registration, its invite or a receipt it or this
   * relay signed), so each account here is one the owner let in.
   */
  Roe<HeldDeviceSet> HeldDevices() const;
  /** `held` is out of date: a registration call has run since it was read, or a registration in it ended. */
  bool Stale(const HeldDeviceSet& held) const;
  /** Counts the registration calls run (register, revoke, invite-revoke, receipt, receipt-revoke), success or not. */
  uint64_t Changes() const;

  /**
   * A call only the owner makes (pp-specs OWNER_STATUS.md; `invite-revoke`): `owner_only` (403) when the relay names
   * no owner or the body's caller is another account, before any key is looked up; else the signed call checked as
   * every one is (CheckSignedCall with Keys()).
   */
  SignedCallCheck CheckOwnerCall(std::string_view op, const Object& body) const;

  /** One registration as the owner sees it (OWNER_STATUS.md § `owner-members`). */
  struct Member {
    Registration registration;
    /** `owner`, `member` or `revoked`. */
    std::string standing;
    /** When revoked: `removed` (the owner's revoke, or the operator's removal) or `previous_owner`; else empty. */
    std::string revoked_why;
  };
  /** The registrations that hold, by account, after `after` (empty: from the first), at most `limit`. */
  Roe<std::vector<Member>> Members(const std::string& after, size_t limit) const;
  /**
   * Whether `account_id` may ask for a quote (pp-specs PAYMENT.md § The quote call): registered here, the owner, or
   * with a usable invite in `body` (checked as at registration); else the refusal (`invite_required`, or
   * `relay_upgrade_required` for an invite this relay can't read).
   */
  std::optional<RelayAnswer> CheckPayer(const std::string& account_id, const Object& body) const;

  /**
   * The provider receipt revokes this relay holds, the highest `revoked_at` per (provider, account), kept 30 days: for
   * the provider's other services on this node (PROVIDER_RECEIPT.md § Revoke: carried in-process).
   */
  std::vector<core::ProviderReceiptRevoke> ReceiptRevokes() const;

  /**
   * The account's paid time on a priced relay (Unix ms, 0 for none); none while the relay is free. With it, `register`
   * and `receipt` need paid time from every account but the owner and end no later than it (`payment_required`
   * otherwise; pp-specs PAYMENT.md § Registering with a priced relay).
   */
  using PaidTime = std::function<std::optional<int64_t>(const std::string& account_id)>;
  void SetPaidTime(PaidTime paid_time);

  /**
   * Told when the owner revokes an invite: the invitee, and whether what the relay keeps for it goes now (`delete_mail`:
   * its waiting mail, its store holds). Each service that keeps things for accounts adds one.
   */
  using OnInviteRevoked = std::function<void(const std::string& invitee, bool delete_mail)>;
  void AddOnInviteRevoked(OnInviteRevoked on_revoked);

private:
  struct State;
  std::shared_ptr<State> state_;
};

} // namespace pp::node::relay
