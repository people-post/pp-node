#include "node/relay/RelayRegistrations.h"

#include "core/base/Iso8601.h"
#include "common/Utilities.h"
#include "common/ValueJson.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/KemKeyBinding.h"
#include "core/crypto/RelayId.h"
#include "core/crypto/TypedBlob.h"
#include "core/error/AppError.h"
#include "core/net/certificate/NodeRelayRecords.h"
#include "core/net/certificate/ProviderReceipt.h"
#include "core/net/certificate/RelayOwnership.h"
#include "core/people/AccountCard.h"

#include <sodium.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <mutex>
#include <unordered_map>
#include <limits>
#include <utility>
#include <vector>

namespace pp::node::relay {
using namespace ::pp::core;
namespace {

std::string Text(const Object& body, const char* key) {
  return body.getString(key).value_or("");
}

std::string RandomId(const size_t bytes) {
  core::ByteVector random(bytes);
  randombytes_buf(random.data(), random.size());
  return Base64UrlEncode(random);
}

/** A typed key field's read: none when it reads, else the answer refusing it. */
std::optional<RelayAnswer> KeyRefusal(const crypto::BlobKind kind, const std::string& b64, const char* what) {
  const core::TypedRead read = core::ReadTypedBlobB64(kind, b64, what);
  if (read.status == TypedBlobStatus::UnknownAlgorithm) {
    return RelayRefusal("relay_upgrade_required", std::string(what) + ": an algorithm this relay does not know");
  }
  if (!read.ok()) {
    return RelayError(400, std::string(what) + " is malformed");
  }
  return std::nullopt;
}

} // namespace

struct RelayRegistrations::State {
  std::shared_ptr<RegistrationStore> store;
  Options options;
  mutable std::mutex mu;
  std::vector<OnInviteRevoked> on_revoked;
  PaidTime paid_time;
  /** The receipt revokes held (the store's, read once), under `mu`. */
  mutable std::vector<core::ProviderReceiptRevoke> revokes;
  /** Registration calls run, bumped after each (HeldDevices reads again when it moved). */
  mutable std::atomic<uint64_t> changes{0};
  /**
   * HeldDevices' cards as last read, by account: the card's length and hash, and its devices, so an unchanged card is
   * not parsed again. Two cards of one account that match on both would keep the earlier card's devices, its own and
   * checked at its registration.
   */
  struct CardDevices {
    size_t size = 0;
    size_t hash = 0;
    std::vector<std::string> peer_ids;
  };
  mutable std::mutex cards_mu;
  mutable std::unordered_map<std::string, CardDevices> cards;

  int64_t Now() const { return options.clock ? options.clock() : util::NowUnixMs(); }

  void LoadRevokes() {
    auto held = store->ReceiptRevokes();
    if (!held) {
      return;
    }
    const int64_t now = Now();
    for (const HeldReceiptRevoke& row : *held) {
      const auto json = TryParseObject(row.record);
      if (!json) {
        continue;
      }
      if (auto revoke = ProviderReceiptRevokeFromJson(*json)) {
        KeepProviderReceiptRevoke(revokes, *revoke, now);
      }
    }
  }

  std::vector<core::ProviderReceiptRevoke> Revokes() const {
    const std::lock_guard<std::mutex> lock(mu);
    return revokes;
  }

  /** Keeps an accepted revoke, in the store and here. */
  Roe<void> Keep(const core::ProviderReceiptRevoke& revoke) const {
    auto stored = store->PutReceiptRevoke(HeldReceiptRevoke{.provider = revoke.provider,
                                                            .account_id = revoke.account_id,
                                                            .revoked_at_ms = revoke.revoked_at,
                                                            .record = DumpJson(ProviderReceiptRevokeToJson(revoke))});
    if (!stored) {
      return stored.error();
    }
    const std::lock_guard<std::mutex> lock(mu);
    KeepProviderReceiptRevoke(revokes, revoke, Now());
    return {};
  }

  /** `revoke` is this relay's own: signed by this relay, at its clock (the one an invite-revoke issues). */
  bool OwnRevoke(const core::ProviderReceiptRevoke& revoke) const {
    return options.certificate && revoke.signer.relay == options.certificate->relay_id;
  }

  /**
   * A receipt revoke held for `registration` reaches it: each revoke's time is compared only with a time of its own
   * writer. This relay's own (issued at its clock by an invite-revoke) meets `registered_at_ms`, this relay's clock at
   * the admission, which a renewal does not move; so an account admitted again after it, by an invite of any date, is
   * not reached. Another signer's meets `admitted_at_ms`, the issued_at of what admitted it.
   */
  bool RevokedSince(const Registration& registration) const {
    if (!options.owner) {
      return false;
    }
    const std::lock_guard<std::mutex> lock(mu);
    return std::any_of(revokes.begin(), revokes.end(), [&](const core::ProviderReceiptRevoke& revoke) {
      if (revoke.provider != *options.owner || revoke.account_id != registration.account_id) {
        return false;
      }
      return revoke.revoked_at >= (OwnRevoke(revoke) ? registration.registered_at_ms : registration.admitted_at_ms);
    });
  }

  /**
   * The owner's authority as this relay holds it (PROVIDER_RECEIPT.md § Who signs): the owner's registered key, the
   * relays its card (as registered here, verified now) lists, and this relay's certificate. None without an owner.
   */
  std::optional<ProviderAuthority> Authority(const int64_t now) const {
    if (!options.owner) {
      return std::nullopt;
    }
    std::vector<core::RelayCertificate> certificates;
    if (options.certificate) {
      certificates.push_back(*options.certificate);
    }
    ProviderAuthority authority{.provider = *options.owner, .certificates = certificates};
    const auto owner = Holding(*options.owner);
    if (!owner) {
      return authority;
    }
    authority.signing_key_b64 = owner->public_key;
    if (const auto json = TryParseObject(owner->account_card); json && !owner->account_card.empty()) {
      if (const auto card = AccountCardFromJson(*json)) {
        if (auto from_card = ProviderAuthorityFromCard(*card, std::move(certificates), now)) {
          return std::move(from_card.value());
        }
      }
    }
    return authority;
  }

  /**
   * Signs for the owner (signer: this relay) when it can: a key to sign with, a certificate, and an owner whose card
   * lists this relay (ownership both ways). The authority to check what it signs; none otherwise.
   */
  std::optional<ProviderAuthority> SigningAuthority(const int64_t now) const {
    if (!options.sign || !options.certificate) {
      return std::nullopt;
    }
    auto authority = Authority(now);
    if (!authority || !OwnsRelayBothWays(authority->provider, authority->owned_relays, *options.certificate)) {
      return std::nullopt;
    }
    return authority;
  }

  /**
   * A receipt for `account`, issued now for 7 days and never past `until` (its registration's, or its admission's,
   * end), as JSON; none
   * when this relay cannot sign for its owner, or what it signed would not verify (its certificate certifies another
   * signing key): the registration then answers without one, as before receipts.
   */
  std::optional<Object> IssueReceipt(const std::string& account, const int64_t until, const int64_t now) const {
    const auto authority = SigningAuthority(now);
    if (!authority || until <= now) {
      return std::nullopt;
    }
    auto receipt = IssueProviderReceipt(
        ProviderReceiptTerms{.provider = authority->provider,
                             .signer = ProviderReceiptSigner{.relay = options.certificate->relay_id},
                             .account_id = account,
                             .services = {},
                             .issued_at = now,
                             .lifetime_ms = std::min(kProviderReceiptLifetimeMs, until - now),
                             .receipt_id = std::nullopt,
                             .ext = {}},
        options.sign);
    if (!receipt) {
      return std::nullopt;
    }
    Object json = ProviderReceiptToJson(*receipt);
    if (!ReceiveProviderReceipt(json, *authority, now).accepted()) {
      return std::nullopt;
    }
    return json;
  }

  std::optional<Registration> Holding(const std::string& account_id) const {
    auto found = store->GetRegistration(account_id);
    if (!found || !*found || (*found)->expires_at_ms <= Now()) {
      return std::nullopt;
    }
    return **found;
  }

  RelayAnswer RegisterStart(const Object& body) const {
    if (options.relay_id.empty()) {
      return RelayRefusal("relay_identity_unavailable", "this relay has no certificate yet");
    }
    const std::string public_key = Text(body, "public_key");
    const std::string kem = Text(body, "kem_public_key_b64");
    if (auto refused = KeyRefusal(crypto::BlobKind::kSignaturePublicKey, public_key, "public_key")) {
      return *refused;
    }
    if (auto refused = KeyRefusal(crypto::BlobKind::kKemPublicKey, kem, "kem_public_key_b64")) {
      return *refused;
    }
    const RegistrationChallenge challenge{.challenge = RandomId(32),
                                          .public_key = public_key,
                                          .kem_public_key = kem,
                                          .nickname = Text(body, "nickname"),
                                          .expires_at_ms = Now() + kChallengeLifetimeMs};
    if (auto stored = store->PutChallenge(challenge); !stored) {
      return RelayError(500, stored.error().message);
    }
    RelayAnswer answer;
    answer.body.set("challenge", challenge.challenge);
    answer.body.set("expires_at", FormatIso8601UnixMs(challenge.expires_at_ms));
    return answer;
  }

  /**
   * What admitted an account: until when, when what admitted it was issued, and the end of that (an invite's; 0 for
   * the owner and a receipt, which renewals keep).
   */
  struct Admission {
    int64_t expires_at = 0;
    int64_t admitted_at = 0;
    int64_t admitted_until = 0;
    /** A member registering again: it keeps when the relay admitted it. */
    bool member = false;
  };

  /**
   * The one "revoked" (NR008), read everywhere: the owner revoked the account here (collect-only, or a receipt revoke
   * held for it), or the relay admitted it before its owner owned the relay (by the relay's clock: an owner's phone
   * that runs behind can't make its fresh members look older). Such a registration collects what waits for it, takes
   * no new mail, is told `"membership": "revoked"`, and needs an invite to register or renew. Never the owner.
   */
  bool IsRevoked(const Registration& registration) const {
    if (options.owner && registration.account_id == *options.owner) {
      return false;
    }
    return registration.collect_only || RevokedSince(registration) ||
           registration.registered_at_ms < options.owner_since_ms;
  }
  /** A member: a registration that holds and is not revoked. It renews and registers again with no invite. */
  bool Member(const Registration& registration) const { return !IsRevoked(registration); }

  /**
   * The relay protocol's check of a provider receipt (PROVIDER_RECEIPT.md § How a service verifies a receipt; § Calls:
   * register takes `receipt` in place of `invite` when the provider already admits the account): every step, for the
   * `relay` service, the request the register call signed with the account's key (over Amp from `peer_id`), the
   * receipt revokes held, and the owner's invite revokes here. Its end caps the registration.
   */
  std::variant<Admission, RelayAnswer> AdmitByReceipt(const std::string& account_id, const std::string& public_key,
                                                      const Object& receipt_json, const std::string& peer_id,
                                                      const int64_t now) const {
    const auto authority = Authority(now);
    if (!authority) {
      return RelayRefusal("invalid_receipt", "this relay names no owner");
    }
    const std::vector<core::ProviderReceiptRevoke> held = Revokes();
    ProviderReceipt receipt;
    const ProviderReceiptCheck check = VerifyProviderReceipt(
        receipt_json, kReceiptServiceRelay, *authority,
        ReceiptRequester{.account_id = account_id, .signing_key_b64 = public_key, .amp_peer_id = peer_id}, held, now,
        &receipt);
    if (!check.accepted()) {
      return RelayRefusal(std::string(ProviderReceiptVerdictName(check.verdict)), check.detail);
    }
    auto revoked_at = store->RevokedAt(account_id);
    if (!revoked_at) {
      return RelayError(500, revoked_at.error().message);
    }
    if (*revoked_at != 0 && receipt.issued_at <= *revoked_at) {
      return RelayRefusal("receipt_revoked", "the owner revoked this account's invite here after the receipt");
    }
    return Admission{.expires_at = std::min(now + kRegistrationLifetimeMs, receipt.expires_at),
                     .admitted_at = receipt.issued_at};
  }

  /**
   * Who may register: the owner, the invite's invitee, or the account a provider receipt admits; the invite's (or
   * receipt's) end caps the registration.
   */
  std::variant<Admission, RelayAnswer> Admit(const std::string& account_id, const std::string& public_key,
                                             const Object& body, const std::string& peer_id, const int64_t now) const {
    if (!options.owner) {
      return RelayRefusal("invite_required", "this relay names no owner, so it admits no one yet");
    }
    if (account_id == *options.owner) {
      return Admission{.expires_at = now + kRegistrationLifetimeMs, .admitted_at = now};
    }
    // A member registers again with no invite (an invite it still sends is not read): 90 days, as a renewal.
    if (const auto held = Holding(account_id); held && Member(*held)) {
      return Admission{
          .expires_at = now + kRegistrationLifetimeMs, .admitted_at = held->admitted_at_ms, .member = true};
    }
    const Object* invite_json = body.getObject("invite");
    if (!invite_json) {
      if (const Object* receipt_json = body.getObject("receipt")) {
        return AdmitByReceipt(account_id, public_key, *receipt_json, peer_id, now);
      }
      return RelayRefusal("invite_required", "an invite from this relay's owner is needed");
    }
    auto invite = UsableInvite(account_id, *invite_json, now);
    if (auto* refused = std::get_if<RelayAnswer>(&invite)) {
      return std::move(*refused);
    }
    const auto& usable = std::get<RelayInvite>(invite);
    return Admission{.expires_at = std::min(now + kRegistrationLifetimeMs, usable.expires_at),
                     .admitted_at = usable.issued_at,
                     .admitted_until = usable.expires_at};
  }

  /** The owner's invite for `account_id`, as at registration (NODE_RELAY_RECORDS.md § Invite), or its refusal. */
  std::variant<RelayInvite, RelayAnswer> UsableInvite(const std::string& account_id, const Object& invite_json,
                                                      const int64_t now) const {
    const auto owner = Holding(*options.owner);
    if (!owner) {
      return RelayRefusal("invite_required", "this relay's owner has not registered here yet");
    }
    auto revoked_at = store->RevokedAt(account_id);
    if (!revoked_at) {
      return RelayError(500, revoked_at.error().message);
    }
    const auto relay_id = RelayId::Parse(options.relay_id);
    if (!relay_id) {
      return RelayRefusal("invite_required", "this relay's id does not parse");
    }
    // NODE_RELAY_RECORDS.md § Invite (NR008): the owner's key, this relay, the invitee, 90 days, now, not revoked. A
    // newer invite_version, an unknown signature algorithm or an unknown critical entry is "update needed",
    // `relay_upgrade_required`; every other refusal `invite_required`.
    auto invite =
        ReceiveRelayInvite(invite_json, *relay_id, *options.owner, account_id, owner->public_key, *revoked_at, now);
    if (!invite) {
      return AppError::IsNewerFormat(invite.error()) ? RelayRefusal("relay_upgrade_required", invite.error().message)
                                                     : RelayRefusal("invite_required", invite.error().message);
    }
    return std::move(invite.value());
  }

  // PAYMENT.md § The quote call: registered here, the owner, or a usable invite in the body.
  std::optional<RelayAnswer> CheckPayer(const std::string& account_id, const Object& body) const {
    if (!options.owner) {
      return RelayRefusal("invite_required", "this relay names no owner, so it admits no one yet");
    }
    if (account_id == *options.owner || Holding(account_id)) {
      return std::nullopt;
    }
    const Object* invite_json = body.getObject("invite");
    if (!invite_json) {
      return RelayRefusal("invite_required", "not registered here, and no invite from this relay's owner");
    }
    auto invite = UsableInvite(account_id, *invite_json, Now());
    if (auto* refused = std::get_if<RelayAnswer>(&invite)) {
      return std::move(*refused);
    }
    return std::nullopt;
  }

  /**
   * PAYMENT.md § Registering with a priced relay: on a priced relay an account but the owner needs paid time, and what
   * is issued ends no later than it (RP007); `payment_required` without it. The cap, or INT64_MAX on a free relay.
   */
  std::variant<int64_t, RelayAnswer> PaidCap(const std::string& account_id, const int64_t now) const {
    PaidTime paid_time;
    {
      const std::lock_guard<std::mutex> lock(mu);
      paid_time = this->paid_time;
    }
    if (!paid_time || (options.owner && account_id == *options.owner)) {
      return std::numeric_limits<int64_t>::max();
    }
    const auto paid = paid_time(account_id);
    if (!paid) {
      return std::numeric_limits<int64_t>::max(); // free
    }
    if (*paid <= now) {
      return RelayRefusal("payment_required", "this relay has a price and this account has no paid time: ask a quote");
    }
    return *paid;
  }

  RelayAnswer Register(const std::string& peer_id, const Object& body) const {
    if (options.relay_id.empty()) {
      return RelayRefusal("relay_identity_unavailable", "this relay has no certificate yet");
    }
    const int64_t now = Now();
    const auto check = CheckSignedCall(*RelaySignedCallSpec("register"), body, options.audience, now, {});
    if (!check.ok()) {
      return check.refusal;
    }
    const std::string& account_id = check.call->account_id;
    auto challenge = store->TakeChallenge(Text(body, "challenge"));
    if (!challenge) {
      return RelayError(500, challenge.error().message);
    }
    if (!*challenge) {
      return RelayError(400, "unknown or expired challenge: start again");
    }
    if ((*challenge)->public_key != Text(body, "public_key")) {
      return RelayError(400, "public_key does not match challenge");
    }
    if ((*challenge)->kem_public_key != Text(body, "kem_public_key_b64")) {
      return RelayError(400, "kem_public_key_b64 does not match challenge");
    }
    auto admitted = Admit(account_id, Text(body, "public_key"), body, peer_id, now);
    if (auto* refusal = std::get_if<RelayAnswer>(&admitted)) {
      return *refusal;
    }
    const Admission admission = std::get<Admission>(admitted);
    auto paid = PaidCap(account_id, now);
    if (auto* refusal = std::get_if<RelayAnswer>(&paid)) {
      return *refusal;
    }
    const int64_t expires_at = std::min(admission.expires_at, std::get<int64_t>(paid));

    const std::string binding = Text(body, "kem_binding_b64");
    if (!binding.empty()) {
      if (auto bound =
              VerifyKemBinding(account_id, Text(body, "public_key"), Text(body, "kem_public_key_b64"), binding);
          !bound) {
        return AppError::IsNewerFormat(bound.error()) ? RelayRefusal("relay_upgrade_required", bound.error().message)
                                                      : RelayError(400, "kem_binding_b64: " + bound.error().message);
      }
    }
    std::string card_text;
    if (const Object* card_json = body.getObject("account_card")) {
      card_text = DumpJson(*card_json);
      if (card_text.size() > kMaxAccountCardBytes) {
        return RelayRefusal("account_card_too_large");
      }
      AccountCard card;
      const SignedReceipt receipt = ReceiveAccountCard(*card_json, now, &card);
      if (receipt.needs_update()) {
        return RelayRefusal("relay_upgrade_required", receipt.detail);
      }
      if (!receipt.accepted()) {
        return RelayRefusal("invalid_account_card", receipt.detail);
      }
      if (card.keys.account_id != account_id) {
        return RelayRefusal("account_card_mismatch", "the card is another account's");
      }
    }

    const auto held = store->GetRegistration(account_id);
    if (!held) {
      return RelayError(500, held.error().message);
    }
    Registration registration;
    registration.account_id = account_id;
    registration.registration_id = *held ? (*held)->registration_id : RandomId(16);
    registration.public_key = Text(body, "public_key");
    registration.kem_public_key = Text(body, "kem_public_key_b64");
    registration.kem_binding = binding;
    registration.nickname = body.getString("nickname").value_or((*challenge)->nickname);
    registration.account_card = !card_text.empty() ? card_text : (*held ? (*held)->account_card : std::string());
    registration.registered_at_ms = admission.member && *held ? (*held)->registered_at_ms : now;
    registration.admitted_at_ms = admission.admitted_at;
    registration.admitted_until_ms = admission.admitted_until;
    registration.expires_at_ms = expires_at;
    registration.collect_only = false; // admitted again: by the owner, or a fresh invite after any revoke
    if (auto stored = store->PutRegistration(registration); !stored) {
      return RelayError(500, stored.error().message);
    }
    RelayAnswer answer;
    answer.body.set("success", true);
    answer.body.set("account_id", account_id);
    answer.body.set("message", "Registered");
    answer.body.set("expires_at", FormatIso8601UnixMs(expires_at));
    answer.body.set("registration_id", registration.registration_id);
    if (!card_text.empty()) {
      answer.body.set("account_card_status", "stored");
    }
    answer.body.set("kem_bound", !binding.empty());
    // The registrar's answer (PROVIDER_RECEIPT.md § Calls): the account's receipt, when this relay signs for its owner.
    if (auto receipt = IssueReceipt(account_id, expires_at, now)) {
      answer.body.set("receipt", std::move(*receipt));
    }
    return answer;
  }

  /**
   * `receipt` (`relay-receipt`, PROVIDER_RECEIPT.md § Calls): a fresh receipt for a registered account the owner still
   * admits, and its registration kept to the receipt's end (a member's: past the invite that admitted it, NR008);
   * `receipt_revoked` once the owner revoked it (its invite, or a receipt revoke held for it) or another owner admitted
   * it; `registrar_unavailable`
   * while this relay cannot sign for its owner (no signing key its certificate certifies, or no ownership both ways).
   */
  RelayAnswer Renew(const Object& body, const CallerKey& keys) const {
    const int64_t now = Now();
    const auto check = CheckSignedCall(*RelaySignedCallSpec("receipt"), body, options.audience, now, keys);
    if (!check.ok()) {
      return check.refusal;
    }
    const std::string& account_id = check.call->account_id;
    const auto registration = Holding(account_id);
    if (!registration) {
      return RelayRefusal("not_registered", "account not registered");
    }
    const bool owner = options.owner && account_id == *options.owner;
    if (!owner && !Member(*registration)) {
      return RelayRefusal("receipt_revoked", "this relay's owner revoked the account, or another owner admitted it");
    }
    // A renewal keeps the registration its receipt carries (Hongwei, 2026-12-01): a full receipt, and the registration
    // to its end. A member renews 90 days at a time (NR008: the invite bounds admission only), within its paid time.
    auto paid = PaidCap(account_id, now);
    if (auto* refusal = std::get_if<RelayAnswer>(&paid)) {
      return *refusal;
    }
    const int64_t until = std::min(now + kRegistrationLifetimeMs, std::get<int64_t>(paid));
    auto receipt = IssueReceipt(account_id, until, now);
    if (!receipt) {
      return RelayRefusal("registrar_unavailable",
                          "this relay issues no receipts for its owner now (no signing key, or the owner's card "
                          "does not list it in owned_relays)");
    }
    if (const auto ends = receipt->getIf<int64_t>("expires_at")) {
      if (auto extended = store->ExtendRegistration(account_id, registration->registration_id, *ends); !extended) {
        return RelayError(500, extended.error().message);
      }
    }
    RelayAnswer answer;
    answer.body.set("receipt", std::move(*receipt));
    return answer;
  }

  CallerKey Keys(const std::shared_ptr<const State>& self) const {
    return [self](const std::string& account_id, const Object&) -> std::variant<std::string, RelayAnswer> {
      auto found = self->store->GetRegistration(account_id);
      if (!found) {
        return RelayError(500, found.error().message);
      }
      if (!*found) {
        return RelayRefusal("not_registered", "account not registered");
      }
      if ((*found)->expires_at_ms <= self->Now()) {
        return RelayRefusal("registration_expired", "registration expired");
      }
      return (*found)->public_key;
    };
  }

  RelayAnswer Revoke(const Object& body, const CallerKey& keys) const {
    const auto check = CheckSignedCall(*RelaySignedCallSpec("revoke"), body, options.audience, Now(), keys);
    if (!check.ok()) {
      return check.refusal;
    }
    auto deleted = store->DeleteRegistration(check.call->account_id, Text(body, "registration_id"));
    if (!deleted) {
      return RelayError(500, deleted.error().message);
    }
    if (!*deleted) {
      return RelayRefusal("registration_mismatch", "another registration is held for this account");
    }
    RelayAnswer answer;
    answer.body.set("success", true);
    return answer;
  }

  /** OWNER_STATUS.md § The calls: another caller is refused `owner_only` before its key is looked up. */
  SignedCallCheck CheckOwnerCall(const std::string_view op, const Object& body, const CallerKey& keys) const {
    const SignedCallSpec& spec = *RelaySignedCallSpec(op);
    if (!options.owner || body.getString(spec.caller_key).value_or("") != *options.owner) {
      return SignedCallCheck{.call = std::nullopt,
                             .refusal = RelayRefusal("owner_only", options.owner ? "only this relay's owner may"
                                                                                 : "this relay names no owner")};
    }
    return CheckSignedCall(spec, body, options.audience, Now(), keys);
  }

  /** Why a revoked registration is (IsRevoked): `removed` wins over `previous_owner`. */
  std::string RevokedWhy(const Registration& registration) const {
    if (registration.collect_only || RevokedSince(registration)) {
      return "removed";
    }
    return "previous_owner";
  }

  RelayAnswer InviteRevoke(const Object& body, const CallerKey& keys) const {
    const int64_t now = Now();
    const auto check = CheckOwnerCall("invite-revoke", body, keys);
    if (!check.ok()) {
      return check.refusal;
    }
    const std::string invitee = Text(body, "invitee_account_id");
    if (invitee == *options.owner) {
      return RelayError(400, "the owner's own account needs no invite to revoke");
    }
    const bool delete_mail = body.getIf<int64_t>("delete_mail").value_or(0) == 1;
    // Recorded at the call's signed time, the owner's own stamp (checked inside the signed-call window), and compared
    // only with the owner's other stamps: an invite is refused when its issued_at is at or before it. This relay's clock
    // plays no part, so an invite the same device signed before the revoke is refused after it, and one it signed
    // after admits, whether that device runs ahead or behind.
    const int64_t stamp = check.call->timestamp;
    if (auto stored = store->PutRevocation(invitee, stamp); !stored) {
      return RelayError(500, stored.error().message);
    }
    const auto held = store->GetRegistration(invitee);
    if (!held) {
      return RelayError(500, held.error().message);
    }
    if (*held && (*held)->admitted_at_ms > stamp) {
      // Admitted after what this revoke reaches (the same call again inside the window, a device's late one): it ends
      // nothing here, so the registration keeps its mail and no receipt revoke is issued for it.
      RelayAnswer answer;
      answer.body.set("revoked", true);
      answer.body.set("delete_mail", delete_mail);
      return answer;
    }
    if (auto marked = store->SetCollectOnly(invitee); !marked) {
      return RelayError(500, marked.error().message);
    }
    // The receipt revoke the provider's other services honour (PROVIDER_RECEIPT.md § Revoke: signer, this relay).
    std::optional<core::ProviderReceiptRevoke> receipt_revoke;
    if (SigningAuthority(now)) {
      auto issued = IssueProviderReceiptRevoke(
          *options.owner, ProviderReceiptSigner{.relay = options.certificate->relay_id}, invitee, now, options.sign);
      if (issued) {
        if (auto kept = Keep(*issued); !kept) {
          return RelayError(500, kept.error().message);
        }
        receipt_revoke = std::move(*issued);
      }
    }
    std::vector<OnInviteRevoked> notify;
    {
      const std::lock_guard<std::mutex> lock(mu);
      notify = on_revoked;
    }
    for (const OnInviteRevoked& tell : notify) {
      tell(invitee, delete_mail);
    }
    RelayAnswer answer;
    answer.body.set("revoked", true);
    answer.body.set("delete_mail", delete_mail);
    if (receipt_revoke) {
      answer.body.set("receipt_revoke", ProviderReceiptRevokeToJson(*receipt_revoke));
    }
    return answer;
  }

  /**
   * `receipt-revoke` (PROVIDER_RECEIPT.md § Revoke, § Calls): an unsigned call carrying a revoke record, which signs
   * itself, from any sender. A revoke of this relay's owner's is kept (the highest per account, 30 days) and ends the
   * account here as the owner's invite-revoke does, without deleting mail: receipts and invites issued at or before it
   * no longer admit, and a registration they admitted takes no new mail (collect-only).
   */
  RelayAnswer ReceiptRevoke(const Object& body) const {
    const int64_t now = Now();
    const auto authority = Authority(now);
    if (!authority) {
      return RelayRefusal("invalid_revoke", "this relay names no owner");
    }
    core::ProviderReceiptRevoke revoke;
    const ProviderReceiptCheck check = ReceiveProviderReceiptRevoke(body, *authority, now, &revoke);
    if (!check.accepted()) {
      return RelayRefusal(std::string(ProviderReceiptVerdictName(check.verdict)), check.detail);
    }
    if (auto kept = Keep(revoke); !kept) {
      return RelayError(500, kept.error().message);
    }
    // This relay's own revoke, sent back: it is at this relay's clock, so it meets only this relay's admission time, and
    // it leaves the invites' row alone (the invite-revoke that issued it recorded the owner's stamp there). Another
    // signer's raises the row and meets the admitting record's issued_at, as the owner's revoke here does.
    const bool own = OwnRevoke(revoke);
    if (!own) {
      if (auto stored = store->PutRevocation(revoke.account_id, revoke.revoked_at); !stored) {
        return RelayError(500, stored.error().message);
      }
    }
    if (const auto held = store->GetRegistration(revoke.account_id);
        held && *held && (own ? (*held)->registered_at_ms : (*held)->admitted_at_ms) <= revoke.revoked_at) {
      if (auto marked = store->SetCollectOnly(revoke.account_id); !marked) {
        return RelayError(500, marked.error().message);
      }
    }
    return RelayAnswer{};
  }

  RelayAnswer AccountCardOf(const Object& body) const {
    const std::string account_id = Text(body, "account_id");
    const auto found = Holding(account_id);
    if (!found) {
      return RelayRefusal("not_registered", "account not registered");
    }
    RelayAnswer answer;
    answer.body.set("account_id", found->account_id);
    if (!found->nickname.empty()) {
      answer.body.set("nickname", found->nickname);
    }
    answer.body.set("signing_public_key_b64", found->public_key);
    answer.body.set("kem_public_key_b64", found->kem_public_key);
    if (!found->kem_binding.empty()) {
      answer.body.set("kem_binding_b64", found->kem_binding);
    }
    if (const auto card = TryParseObject(found->account_card); card && !found->account_card.empty()) {
      answer.body.set("account_card", *card);
    }
    answer.body.set("expires_at", FormatIso8601UnixMs(found->expires_at_ms));
    answer.body.set("endpoints", Object::array({}));
    answer.body.set("entity_kind", "person");
    return answer;
  }
};

RelayRegistrations::RelayRegistrations(std::shared_ptr<RegistrationStore> store, Options options)
    : state_(std::make_shared<State>()) {
  state_->store = std::move(store);
  state_->options = std::move(options);
  state_->LoadRevokes();
}

void RelayRegistrations::AddCalls(RelayCallRouter& router) const {
  const std::shared_ptr<const State> state = state_;
  const CallerKey keys = state->Keys(state);
  router.Add("register_start", [state](const std::string&, const Object& body) { return state->RegisterStart(body); });
  // A call that may change a registration counts once it has run, so a read begun before it is read again.
  const auto counted = [state](RelayAnswer answer) {
    ++state->changes;
    return answer;
  };
  router.Add("register", [state, counted](const std::string& peer_id, const Object& body) {
    return counted(state->Register(peer_id, body));
  });
  router.Add("revoke", [state, keys, counted](const std::string&, const Object& body) {
    return counted(state->Revoke(body, keys));
  });
  router.Add("invite-revoke", [state, keys, counted](const std::string&, const Object& body) {
    return counted(state->InviteRevoke(body, keys));
  });
  router.Add("receipt", [state, keys, counted](const std::string&, const Object& body) {
    return counted(state->Renew(body, keys));
  });
  router.Add("receipt-revoke",
             [state, counted](const std::string&, const Object& body) { return counted(state->ReceiptRevoke(body)); });
  router.Add("account_card", [state](const std::string&, const Object& body) { return state->AccountCardOf(body); });
}

CallerKey RelayRegistrations::Keys() const {
  return state_->Keys(state_);
}

bool RelayRegistrations::TakesMail(const std::string& account_id) const {
  const auto found = state_->Holding(account_id);
  return found && !state_->IsRevoked(*found);
}

bool RelayRegistrations::Revoked(const std::string& account_id) const {
  const auto found = state_->Holding(account_id);
  return found && state_->IsRevoked(*found);
}

std::optional<Registration> RelayRegistrations::Find(const std::string& account_id) const {
  return state_->Holding(account_id);
}

SignedCallCheck RelayRegistrations::CheckOwnerCall(const std::string_view op, const Object& body) const {
  return state_->CheckOwnerCall(op, body, Keys());
}

Roe<std::vector<RelayRegistrations::Member>> RelayRegistrations::Members(const std::string& after,
                                                                         const size_t limit) const {
  auto page = state_->store->ListHeldRegistrations(after, limit);
  if (!page) {
    return page.error();
  }
  std::vector<Member> members;
  members.reserve(page->size());
  for (Registration& registration : *page) {
    Member member;
    if (state_->options.owner && registration.account_id == *state_->options.owner) {
      member.standing = "owner";
    } else if (state_->IsRevoked(registration)) {
      member.standing = "revoked";
      member.revoked_why = state_->RevokedWhy(registration);
    } else {
      member.standing = "member";
    }
    member.registration = std::move(registration);
    members.push_back(std::move(member));
  }
  return members;
}

namespace {

/**
 * The devices' PeerIds on a card's JSON, at most kMaxAccountCardDevices. The card was checked whole at registration:
 * they are read as they are, not checked again.
 */
std::vector<std::string> CardDevicePeerIds(const std::string& card_text) {
  std::vector<std::string> peer_ids;
  const auto card = TryParseObject(card_text);
  const Array* devices = card ? card->getArray("devices") : nullptr;
  if (devices == nullptr) {
    return peer_ids;
  }
  for (const Value& device : devices->elements) {
    if (peer_ids.size() == core::kMaxAccountCardDevices) {
      break;
    }
    const auto* entry = std::get_if<ObjectPtr>(&device);
    if (entry == nullptr || *entry == nullptr) {
      continue;
    }
    if (auto peer_id = (*entry)->getString("peer_id"); peer_id && !peer_id->empty()) {
      peer_ids.push_back(std::move(*peer_id));
    }
  }
  return peer_ids;
}

} // namespace

Roe<RelayRegistrations::HeldDeviceSet> RelayRegistrations::HeldDevices() const {
  constexpr size_t kPage = 256;
  HeldDeviceSet held;
  held.changes = state_->changes.load();
  const std::lock_guard<std::mutex> lock(state_->cards_mu); // one read at a time: the cards it keeps are its own
  auto& cards = state_->cards;
  std::unordered_map<std::string, State::CardDevices> seen;
  std::string after;
  for (;;) {
    auto page = Members(after, kPage);
    if (!page) {
      return page.error();
    }
    for (const Member& member : *page) {
      const Registration& registration = member.registration;
      if (member.standing == "revoked" || registration.account_card.empty()) {
        continue;
      }
      if (registration.expires_at_ms > 0 && (held.until_ms == 0 || registration.expires_at_ms < held.until_ms)) {
        held.until_ms = registration.expires_at_ms;
      }
      State::CardDevices read;
      read.size = registration.account_card.size();
      read.hash = std::hash<std::string>{}(registration.account_card);
      if (const auto known = cards.find(registration.account_id);
          known != cards.end() && known->second.size == read.size && known->second.hash == read.hash) {
        read.peer_ids = known->second.peer_ids;
      } else {
        read.peer_ids = CardDevicePeerIds(registration.account_card);
      }
      held.peer_ids.insert(held.peer_ids.end(), read.peer_ids.begin(), read.peer_ids.end());
      seen.emplace(registration.account_id, std::move(read));
    }
    if (page->size() < kPage) {
      break;
    }
    after = page->back().registration.account_id;
  }
  cards = std::move(seen); // an account no longer read in is dropped
  std::sort(held.peer_ids.begin(), held.peer_ids.end());
  held.peer_ids.erase(std::unique(held.peer_ids.begin(), held.peer_ids.end()), held.peer_ids.end());
  return held;
}

bool RelayRegistrations::Stale(const HeldDeviceSet& held) const {
  return held.changes != state_->changes.load() || (held.until_ms != 0 && state_->Now() >= held.until_ms);
}

uint64_t RelayRegistrations::Changes() const {
  return state_->changes.load();
}

std::optional<RelayAnswer> RelayRegistrations::CheckPayer(const std::string& account_id, const Object& body) const {
  return state_->CheckPayer(account_id, body);
}

std::vector<core::ProviderReceiptRevoke> RelayRegistrations::ReceiptRevokes() const {
  return state_->Revokes();
}

void RelayRegistrations::SetPaidTime(PaidTime paid_time) {
  const std::lock_guard<std::mutex> lock(state_->mu);
  state_->paid_time = std::move(paid_time);
}

void RelayRegistrations::AddOnInviteRevoked(OnInviteRevoked on_revoked) {
  const std::lock_guard<std::mutex> lock(state_->mu);
  state_->on_revoked.push_back(std::move(on_revoked));
}

} // namespace pp::node::relay
