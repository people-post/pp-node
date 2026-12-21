#include "node/relay/RelaySignedCall.h"

#include "core/crypto/MlDsa.h"
#include "core/crypto/TypedBlob.h"
#include "core/net/RegistrationSignPayload.h"
#include "core/net/RelayApiSignPayload.h"
#include "core/net/RelayMailboxSignPayload.h"
#include "core/net/RelaySignBytes.h"

#include <map>
#include <utility>
#include <vector>

namespace pp::node::relay {
using namespace ::pp::core;
namespace {

using crypto::BlobKind;

std::string Text(const Object& body, const char* key) {
  return body.getString(key).value_or("");
}

/** Every named field is a non-empty string. */
bool Has(const Object& body, std::initializer_list<const char*> keys) {
  for (const char* key : keys) {
    if (Text(body, key).empty()) {
      return false;
    }
  }
  return true;
}

std::optional<int64_t> Timestamp(const Object& body) {
  return body.getIf<int64_t>("timestamp");
}

/** A reader call's layout: the requester, then one string (a cursor, a time). */
SignedCallSpec Reader(const char* text_key,
                      core::ByteVector (*build)(const std::string&, const std::string&, const std::string&, int64_t,
                                                const pp::ExtArea&)) {
  return SignedCallSpec{
      .domain = kRelayApiDomain,
      .caller_key = "requester_account_id",
      .bytes = [text_key, build](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
        const auto ts = Timestamp(body);
        if (!ts || !Has(body, {"requester_account_id"}) || !body.getString(text_key)) {
          return core::ByteVector{};
        }
        return build(audience, Text(body, "requester_account_id"), Text(body, text_key), *ts, ext);
      }};
}

SignedCallSpec Device(const char* last_key,
                      core::ByteVector (*build)(const std::string&, const std::string&, const std::string&,
                                                const std::string&, const std::string&, int64_t, const pp::ExtArea&)) {
  return SignedCallSpec{
      .domain = kRelayApiDomain,
      .caller_key = "account_id",
      .bytes = [last_key, build](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
        const auto ts = Timestamp(body);
        if (!ts || !Has(body, {"account_id", "platform", "device_id", last_key})) {
          return core::ByteVector{};
        }
        return build(audience, Text(body, "account_id"), Text(body, "platform"), Text(body, "device_id"),
                     Text(body, last_key), *ts, ext);
      }};
}

const std::map<std::string, SignedCallSpec, std::less<>>& Specs() {
  static const std::map<std::string, SignedCallSpec, std::less<>> kSpecs = [] {
    std::map<std::string, SignedCallSpec, std::less<>> specs;
    specs["register"] =
        SignedCallSpec{.domain = kRelayRegisterDomain,
                       .caller_key = {},
                       .bytes = [](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
                         const auto ts = Timestamp(body);
                         if (!ts || !Has(body, {"challenge", "public_key", "kem_public_key_b64"})) {
                           return core::ByteVector{};
                         }
                         return BuildRegistrationSignBytes(audience, Text(body, "challenge"), Text(body, "public_key"),
                                                           Text(body, "kem_public_key_b64"), *ts, ext);
                       }};
    specs["revoke"] =
        SignedCallSpec{.domain = kRelayRevokeDomain,
                       .caller_key = "account_id",
                       .bytes = [](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
                         const auto ts = Timestamp(body);
                         if (!ts || !Has(body, {"account_id", "registration_id"})) {
                           return core::ByteVector{};
                         }
                         return BuildAccountRevokeSignBytes(audience, Text(body, "account_id"),
                                                            Text(body, "registration_id"), *ts, ext);
                       }};
    specs["send"] = SignedCallSpec{
        .domain = kRelayApiDomain,
        .caller_key = "sender_account_id",
        .bytes = [](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
          const auto ts = Timestamp(body);
          const auto index_key = body.getNonNegInt("index_key");
          if (!ts || !index_key || !Has(body, {"sender_account_id", "recipient_account_id", "stream_id"})) {
            return core::ByteVector{};
          }
          return BuildMailboxSendSignBytes(audience, Text(body, "sender_account_id"),
                                           Text(body, "recipient_account_id"), Text(body, "stream_id"), *index_key, *ts,
                                           ext);
        }};
    specs["poll_inbox"] = Reader("cursor", &BuildMailboxPollSignBytes);
    specs["watch"] = specs["poll_inbox"]; // AMP.md § watch: a signed poll_inbox body
    specs["ack_inbox"] = Reader("cursor", &BuildMailboxAckSignBytes);
    specs["clear_inbox"] = Reader("before_created_at", &BuildMailboxClearSignBytes);
    specs["stream_history"] =
        SignedCallSpec{.domain = kRelayApiDomain,
                       .caller_key = "requester_account_id",
                       .bytes = [](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
                         const auto ts = Timestamp(body);
                         const auto limit = body.getNonNegInt("limit");
                         const std::string order = Text(body, "order");
                         if (!ts || !limit || !Has(body, {"requester_account_id", "sender_account_id", "stream_id"}) ||
                             (!order.empty() && order != "asc" && order != "desc")) {
                           return core::ByteVector{};
                         }
                         MailboxStreamHistoryFields fields;
                         fields.requester_account_id = Text(body, "requester_account_id");
                         fields.sender_account_id = Text(body, "sender_account_id");
                         fields.stream_id = Text(body, "stream_id");
                         fields.min_index_key = body.getNonNegInt("min_index_key");
                         fields.max_index_key = body.getNonNegInt("max_index_key");
                         fields.limit = *limit;
                         fields.descending = order == "desc";
                         return BuildMailboxStreamHistorySignBytes(audience, fields, *ts, ext);
                       }};
    // The owner's revoke of an invite (NODE_RELAY_RECORDS.md § Revoke): account_id (the owner), invitee_account_id,
    // u8 delete_mail, i64 timestamp.
    specs["invite-revoke"] = SignedCallSpec{
        .domain = kRelayInviteRevokeDomain,
        .caller_key = "account_id",
        .bytes = [](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
          const auto ts = Timestamp(body);
          const auto delete_mail = body.getIf<int64_t>("delete_mail");
          if (!ts || !delete_mail || (*delete_mail != 0 && *delete_mail != 1) ||
              !Has(body, {"account_id", "invitee_account_id"})) {
            return core::ByteVector{};
          }
          return BuildRelayInviteRevokeSignBytes(audience, Text(body, "account_id"), Text(body, "invitee_account_id"),
                                                 *delete_mail == 1, *ts, ext);
        }};
    // The registrar renews an account's provider receipt (PROVIDER_RECEIPT.md § Calls): account_id, i64 timestamp.
    specs["receipt"] =
        SignedCallSpec{.domain = kRelayReceiptDomain,
                       .caller_key = "account_id",
                       .bytes = [](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
                         const auto ts = Timestamp(body);
                         if (!ts || !Has(body, {"account_id"})) {
                           return core::ByteVector{};
                         }
                         return BuildRelayReceiptRenewSignBytes(audience, Text(body, "account_id"), *ts, ext);
                       }};
    // A person's app claims a new node (CLAIM.md § claim): account_id, its typed key, the claim secret, the
    // certificate, i64 timestamp. The caller's key is the body's own, checked against account_id (RelayClaim).
    specs["claim"] = SignedCallSpec{
        .domain = kRelayClaimDomain,
        .caller_key = "account_id",
        .bytes = [](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
          const auto ts = Timestamp(body);
          if (!ts || !Has(body, {"account_id", "public_key_b64", "secret", "certificate_b64"})) {
            return core::ByteVector{};
          }
          return BuildRelayClaimSignBytes(audience, Text(body, "account_id"), Text(body, "public_key_b64"),
                                          Text(body, "secret"), Text(body, "certificate_b64"), *ts, ext);
        }};
    // The owner reads its relay (OWNER_STATUS.md § The calls): account_id (the owner), [LenUtf8 after,] i64 timestamp,
    // core's bytes.
    specs["owner-status"] =
        SignedCallSpec{.domain = kRelayOwnerStatusDomain,
                       .caller_key = "account_id",
                       .bytes = [](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
                         const auto ts = Timestamp(body);
                         if (!ts || !Has(body, {"account_id"})) {
                           return core::ByteVector{};
                         }
                         return BuildRelayOwnerStatusSignBytes(audience, Text(body, "account_id"), *ts, ext);
                       }};
    specs["owner-members"] =
        SignedCallSpec{.domain = kRelayOwnerMembersDomain,
                       .caller_key = "account_id",
                       .bytes = [](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
                         const auto ts = Timestamp(body);
                         const auto after = body.getString("after"); // empty for the first page
                         if (!ts || !after || !Has(body, {"account_id"})) {
                           return core::ByteVector{};
                         }
                         return BuildRelayOwnerMembersSignBytes(audience, Text(body, "account_id"), *after, *ts, ext);
                       }};
    // A quote or the status (PAYMENT.md § The quote call): the body's own typed key names the account, as at
    // registration (no KEM key); u64 periods, i64 timestamp.
    specs["pay-quote"] =
        SignedCallSpec{.domain = kRelayPayQuoteDomain,
                       .caller_key = {},
                       .bytes = [](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
                         const auto ts = Timestamp(body);
                         const auto periods = body.getNonNegInt("periods");
                         if (!ts || !periods || !Has(body, {"public_key"})) {
                           return core::ByteVector{};
                         }
                         return BuildRelayPayQuoteSignBytes(audience, Text(body, "public_key"), *periods, *ts, ext);
                       }};
    specs["device_register"] = Device("push_token", &BuildRelayApiDeviceRegisterSignBytes);
    specs["device_unregister"] = Device("binding_id", &BuildRelayApiDeviceUnregisterSignBytes);
    return specs;
  }();
  return kSpecs;
}

/** A typed blob's read as an answer: none when it reads; an unknown algorithm is "update needed", else malformed. */
std::optional<RelayAnswer> AlgorithmRefusal(const core::TypedRead& read, const char* what) {
  if (read.status == TypedBlobStatus::UnknownAlgorithm) {
    return RelayRefusal("relay_upgrade_required", std::string(what) + ": an algorithm this relay does not know");
  }
  if (!read.ok()) {
    return RelayError(400, std::string(what) + " is malformed");
  }
  return std::nullopt;
}

SignedCallCheck Refused(RelayAnswer answer) {
  return SignedCallCheck{.call = std::nullopt, .refusal = std::move(answer)};
}

} // namespace

const SignedCallSpec* RelaySignedCallSpec(const std::string_view op) {
  const auto& specs = Specs();
  const auto it = specs.find(op);
  return it == specs.end() ? nullptr : &it->second;
}

SignedCallCheck CheckSignedCall(const SignedCallSpec& spec, const Object& body, const std::string& audience,
                                const int64_t now_ms, const CallerKey& key) {
  // 1. The sign version, from the body alone.
  if (!body.entries().contains("sign_version") || body.isNull("sign_version")) {
    return Refused(RelayRefusal("client_upgrade_required", "no sign_version: this client is older than the relay"));
  }
  const auto version = body.getIf<int64_t>("sign_version");
  if (!version || *version > kRelaySignVersion) {
    return Refused(RelayRefusal("relay_upgrade_required", "a sign_version this relay does not read"));
  }
  if (*version < kRelaySignVersion) {
    return Refused(RelayRefusal("client_upgrade_required", "sign_version " + std::to_string(*version) + " is older"));
  }
  // 2. The audience: this relay's PeerId.
  if (Text(body, "audience") != audience) {
    return Refused(RelayRefusal("wrong_audience", "signed for another relay"));
  }
  // 3. The fields, the area and the typed blobs' algorithms.
  auto ext = ReadExtB64(body);
  if (!ext) {
    return Refused(RelayError(400, "ext_b64 is malformed"));
  }
  const auto timestamp = Timestamp(body);
  if (!timestamp) {
    return Refused(RelayError(400, "no timestamp"));
  }
  const bool registering = spec.caller_key.empty();
  const core::TypedRead signature =
      core::ReadTypedBlobB64(crypto::BlobKind::kSignature, Text(body, "signature"), "signature");
  if (auto refused = AlgorithmRefusal(signature, "signature")) {
    return Refused(std::move(*refused));
  }
  std::string account_id;
  std::string key_b64;
  if (registering) {
    const core::TypedRead own =
        core::ReadTypedBlobB64(crypto::BlobKind::kSignaturePublicKey, Text(body, "public_key"), "public_key");
    if (auto refused = AlgorithmRefusal(own, "public_key")) {
      return Refused(std::move(*refused));
    }
    // Registration carries a KEM key (its bytes need one); `pay-quote` doesn't.
    if (body.entries().contains("kem_public_key_b64")) {
      const core::TypedRead kem =
          core::ReadTypedBlobB64(crypto::BlobKind::kKemPublicKey, Text(body, "kem_public_key_b64"), "KEM key");
      if (auto refused = AlgorithmRefusal(kem, "kem_public_key_b64")) {
        return Refused(std::move(*refused));
      }
    }
    auto id = AccountIdFromMlDsaPublicKey(own.raw);
    if (!id) {
      return Refused(RelayError(400, "public_key names no account"));
    }
    account_id = std::move(*id);
    key_b64 = Text(body, "public_key");
  } else {
    account_id = Text(body, spec.caller_key.c_str());
    if (account_id.empty()) {
      return Refused(RelayError(400, "no " + spec.caller_key));
    }
  }
  if (body.entries().contains("sender_public_key_b64")) {
    const core::TypedRead sender = core::ReadTypedBlobB64(crypto::BlobKind::kSignaturePublicKey,
                                                          Text(body, "sender_public_key_b64"), "sender key");
    if (auto refused = AlgorithmRefusal(sender, "sender_public_key_b64")) {
      return Refused(std::move(*refused));
    }
  }
  const core::ByteVector bytes = spec.bytes ? spec.bytes(body, audience, *ext) : core::ByteVector{};
  if (bytes.empty()) {
    return Refused(RelayError(400, "the call's fields are malformed"));
  }
  // 4. The window.
  if (*timestamp > now_ms + kSignedCallWindowMs || *timestamp < now_ms - kSignedCallWindowMs) {
    return Refused(RelayError(401, "Timestamp outside allowed window"));
  }
  // 5. The caller's key.
  if (!registering) {
    if (!key) {
      return Refused(RelayRefusal("not_registered", "account not registered"));
    }
    auto found = key(account_id, body);
    if (auto* refusal = std::get_if<RelayAnswer>(&found)) {
      return Refused(std::move(*refusal));
    }
    key_b64 = std::get<std::string>(std::move(found));
  }
  const core::TypedRead public_key =
      core::ReadTypedBlobB64(crypto::BlobKind::kSignaturePublicKey, key_b64, "account key");
  if (auto refused = AlgorithmRefusal(public_key, "the account's key")) {
    return Refused(std::move(*refused));
  }
  // 6. The signature, over the bytes built with this relay's PeerId.
  if (!VerifyTyped(public_key, bytes, signature)) {
    return Refused(RelayError(401, "Signature verification failed"));
  }
  // 7. An unknown critical entry, after the signature.
  if (ext->HasUnknownCritical({})) {
    return Refused(RelayRefusal("relay_upgrade_required", "an extension entry this relay does not know"));
  }
  return SignedCallCheck{
      .call = SignedCall{.account_id = std::move(account_id), .timestamp = *timestamp, .ext = std::move(*ext)},
      .refusal = {}};
}

} // namespace pp::node::relay
