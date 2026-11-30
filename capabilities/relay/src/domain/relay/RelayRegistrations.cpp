#include "domain/relay/RelayRegistrations.h"

#include "domain/relay/RelayInvite.h"

#include "common/Iso8601.h"
#include "common/Utilities.h"
#include "common/ValueJson.h"
#include "foundation/crypto/CryptoUtil.h"
#include "foundation/crypto/KemKeyBinding.h"
#include "foundation/crypto/TypedBlob.h"
#include "foundation/error/AppError.h"
#include "lib/people/AccountCard.h"

#include <sodium.h>

#include <algorithm>
#include <mutex>
#include <utility>
#include <vector>

namespace pbr::relay {
namespace {

std::string Text(const Object& body, const char* key) {
  return body.getString(key).value_or("");
}

std::string RandomId(const size_t bytes) {
  ByteVector random(bytes);
  randombytes_buf(random.data(), random.size());
  return Base64UrlEncode(random);
}

/** A typed key field's read: none when it reads, else the answer refusing it. */
std::optional<RelayAnswer> KeyRefusal(const pp::BlobKind kind, const std::string& b64, const char* what) {
  const TypedRead read = ReadTypedBlobB64(kind, b64, what);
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
  OnInviteRevoked on_revoked;

  int64_t Now() const { return options.clock ? options.clock() : util::NowUnixMs(); }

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
    if (auto refused = KeyRefusal(pp::BlobKind::kSignaturePublicKey, public_key, "public_key")) {
      return *refused;
    }
    if (auto refused = KeyRefusal(pp::BlobKind::kKemPublicKey, kem, "kem_public_key_b64")) {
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

  /** Who may register: the owner, or the invite's invitee; the invite's end caps the registration. */
  std::variant<int64_t, RelayAnswer> Admit(const std::string& account_id, const Object& body, const int64_t now) const {
    if (!options.owner) {
      return RelayRefusal("invite_required", "this relay names no owner, so it admits no one yet");
    }
    if (account_id == *options.owner) {
      return now + kRegistrationLifetimeMs;
    }
    const Object* invite_json = body.getObject("invite");
    if (!invite_json) {
      return RelayRefusal("invite_required", "an invite from this relay's owner is needed");
    }
    auto invite = InviteFromJson(*invite_json);
    if (!invite) {
      return RelayRefusal("invite_required", invite.error().message);
    }
    const auto owner = Holding(*options.owner);
    if (!owner) {
      return RelayRefusal("invite_required", "this relay's owner has not registered here yet");
    }
    auto revoked_at = store->RevokedAt(account_id);
    if (!revoked_at) {
      return RelayError(500, revoked_at.error().message);
    }
    if (auto refused =
            CheckInvite(*invite, options.relay_id, *options.owner, account_id, owner->public_key, *revoked_at, now)) {
      return *refused;
    }
    return std::min(now + kRegistrationLifetimeMs, invite->expires_at);
  }

  RelayAnswer Register(const Object& body) const {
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
    auto admitted = Admit(account_id, body, now);
    if (auto* refusal = std::get_if<RelayAnswer>(&admitted)) {
      return *refusal;
    }
    const int64_t expires_at = std::get<int64_t>(admitted);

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
    registration.registered_at_ms = *held ? (*held)->registered_at_ms : now;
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

  RelayAnswer InviteRevoke(const Object& body, const CallerKey& keys) const {
    const int64_t now = Now();
    const auto check = CheckSignedCall(*RelaySignedCallSpec("invite-revoke"), body, options.audience, now, keys);
    if (!check.ok()) {
      return check.refusal;
    }
    if (!options.owner || check.call->account_id != *options.owner) {
      return RelayError(403, "only this relay's owner revokes its invites");
    }
    const std::string invitee = Text(body, "invitee_account_id");
    if (invitee == *options.owner) {
      return RelayError(400, "the owner's own account needs no invite to revoke");
    }
    const bool delete_mail = body.getIf<int64_t>("delete_mail").value_or(0) == 1;
    if (auto stored = store->PutRevocation(invitee, now); !stored) {
      return RelayError(500, stored.error().message);
    }
    if (auto marked = store->SetCollectOnly(invitee); !marked) {
      return RelayError(500, marked.error().message);
    }
    OnInviteRevoked notify;
    {
      const std::lock_guard<std::mutex> lock(mu);
      notify = on_revoked;
    }
    if (notify) {
      notify(invitee, delete_mail);
    }
    RelayAnswer answer;
    answer.body.set("revoked", true);
    answer.body.set("delete_mail", delete_mail);
    return answer;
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
}

void RelayRegistrations::AddCalls(RelayCallRouter& router) const {
  const std::shared_ptr<const State> state = state_;
  const CallerKey keys = state->Keys(state);
  router.Add("register_start", [state](const std::string&, const Object& body) { return state->RegisterStart(body); });
  router.Add("register", [state](const std::string&, const Object& body) { return state->Register(body); });
  router.Add("revoke", [state, keys](const std::string&, const Object& body) { return state->Revoke(body, keys); });
  router.Add("invite-revoke",
             [state, keys](const std::string&, const Object& body) { return state->InviteRevoke(body, keys); });
  router.Add("account_card", [state](const std::string&, const Object& body) { return state->AccountCardOf(body); });
}

CallerKey RelayRegistrations::Keys() const {
  return state_->Keys(state_);
}

bool RelayRegistrations::TakesMail(const std::string& account_id) const {
  const auto found = state_->Holding(account_id);
  return found && !found->collect_only;
}

std::optional<Registration> RelayRegistrations::Find(const std::string& account_id) const {
  return state_->Holding(account_id);
}

void RelayRegistrations::SetOnInviteRevoked(OnInviteRevoked on_revoked) {
  const std::lock_guard<std::mutex> lock(state_->mu);
  state_->on_revoked = std::move(on_revoked);
}

} // namespace pbr::relay
