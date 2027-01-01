#pragma once

#include "common/Error.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

struct sqlite3;

namespace pp::node::relay {
using namespace ::pp::core;

/** A pending registration: the challenge `register_start` gave, and the keys it was given for. */
struct RegistrationChallenge {
  std::string challenge;
  std::string public_key;
  std::string kem_public_key;
  std::string nickname;
  int64_t expires_at_ms = 0;
};

/** An account registered at this relay. */
struct Registration {
  std::string account_id;
  /** The id `register` answered; `revoke` names it (a late revoke leaves a newer registration alone). */
  std::string registration_id;
  /** Typed signing key, base64: what the account's signed calls are checked with. */
  std::string public_key;
  std::string kem_public_key;
  /** Its KEM binding v2 as received; empty without one. */
  std::string kem_binding;
  std::string nickname;
  /** The account card as received (JSON); empty without one. */
  std::string account_card;
  /**
   * When this relay admitted it, by its own clock: at the registration an invite, a receipt or ownership admitted,
   * kept while it renews as a member (NR008). A member admitted before its owner's RelayOwnerSince needs an invite.
   */
  int64_t registered_at_ms = 0;
  /**
   * When what admitted it was issued: its invite's `issued_at`, or the time the owner registered. A provider receipt
   * revoke at or after it ends the admission (pp-specs PROVIDER_RECEIPT.md § Revoke); 0 for a schema 1 registration.
   */
  int64_t admitted_at_ms = 0;
  /**
   * The end of what admitted it: its invite's `expires_at`; 0 for the owner and for a provider receipt, whose renewals
   * at the registrar keep the registration (RelayRegistrations' `receipt`).
   */
  int64_t admitted_until_ms = 0;
  int64_t expires_at_ms = 0;
  /** The owner revoked its invite: it takes no new mail and is not renewed, its waiting mail stays (NR008). */
  bool collect_only = false;
};

/** A provider receipt revoke the relay holds (pp-specs PROVIDER_RECEIPT.md § Revoke): its record as received. */
struct HeldReceiptRevoke {
  std::string provider;
  std::string account_id;
  int64_t revoked_at_ms = 0;
  /** The revoke's JSON, verified when it was kept. */
  std::string record;
};

/**
 * The relay role's store (projects/node-services SV007): `<profile dir>/relay/registrations.db` (0600, its folder
 * 0700): challenges, registrations, the owner's invite revocations and the provider receipt revokes it holds. Its
 * schema version is checked as the mailbox's (NR001: a newer one is refused, untouched); schema 1 is moved to 2 in
 * place. Thread-safe.
 */
class RegistrationStore {
public:
  static constexpr int kSchemaVersion = 2; // free to change until pp-node-plus's first release (NR5)
  static constexpr const char* kFileName = "registrations.db";
  using Clock = std::function<int64_t()>;

  static Roe<std::unique_ptr<RegistrationStore>> Open(const std::string& dir, Clock clock = {});
  ~RegistrationStore();
  RegistrationStore(const RegistrationStore&) = delete;
  RegistrationStore& operator=(const RegistrationStore&) = delete;

  Roe<void> PutChallenge(const RegistrationChallenge& challenge);
  /** Takes the challenge out (one use); none when unknown or past its time. */
  Roe<std::optional<RegistrationChallenge>> TakeChallenge(const std::string& challenge);

  /** Creates or replaces the account's registration. */
  Roe<void> PutRegistration(const Registration& registration);
  Roe<std::optional<Registration>> GetRegistration(const std::string& account_id);
  /** Removes it when its id is `registration_id`; false when another (or none) is held. */
  Roe<bool> DeleteRegistration(const std::string& account_id, const std::string& registration_id);
  Roe<void> SetCollectOnly(const std::string& account_id);
  /** Moves the registration `registration_id` of the account to end at `expires_at_ms` when that is later. */
  Roe<void> ExtendRegistration(const std::string& account_id, const std::string& registration_id,
                               int64_t expires_at_ms);

  /**
   * `invitee`'s invites issued at or before `at_ms` no longer admit: an owner's revoke, at its signed time, or an
   * operator's remove, at this relay's clock plus the skew an invite may run ahead (every invite the relay could have
   * taken until then). An invite must pass both, so a revocation held already at a later time stays: the row only
   * moves forward.
   */
  Roe<void> PutRevocation(const std::string& invitee, int64_t at_ms);
  /** When the owner last revoked `invitee` (0: never). */
  Roe<int64_t> RevokedAt(const std::string& invitee);

  /** Registrations that hold now. */
  Roe<int64_t> CountRegistrations();
  /** Every registration kept (those past their end too, until the upkeep removes them), by account. */
  Roe<std::vector<Registration>> ListRegistrations();
  /** The registrations that hold (their end not passed), by account, after `after` (empty: from the first), at most
   * `limit`. */
  Roe<std::vector<Registration>> ListHeldRegistrations(const std::string& after, size_t limit);
  /**
   * Keeps `revoke` when it is the highest `revoked_at` held for its provider and account (else changes nothing): true
   * when it was kept.
   */
  Roe<bool> PutReceiptRevoke(const HeldReceiptRevoke& revoke);
  /** Every receipt revoke held. */
  Roe<std::vector<HeldReceiptRevoke>> ReceiptRevokes();

  /**
   * Deletes challenges and registrations past their time, and receipt revokes 30 days past their `revoked_at` (every
   * receipt they could refuse has expired); how many.
   */
  Roe<int64_t> Expire();

  const std::string& Path() const { return path_; }

private:
  RegistrationStore(sqlite3* db, std::string path, Clock clock);
  int64_t Now() const;

  mutable std::mutex mu_;
  sqlite3* db_ = nullptr;
  std::string path_;
  Clock clock_;
};

} // namespace pp::node::relay
