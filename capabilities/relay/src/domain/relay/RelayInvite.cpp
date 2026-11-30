#include "domain/relay/RelayInvite.h"

#include "foundation/crypto/CryptoUtil.h"
#include "foundation/crypto/SignedBytes.h"
#include "foundation/crypto/TypedBlob.h"

#include <utility>

namespace pbr::relay {

std::optional<std::string> RelayOwner(const RelayCertificate& certificate) {
  const auto* entry = certificate.body.ext.Find(kOwnerEntryType);
  if (!entry) {
    return std::nullopt;
  }
  SignedBlobReader in(entry->value);
  std::string provider = in.Utf8();
  if (!in.Done() || provider.empty()) {
    return std::nullopt;
  }
  return provider;
}

pp::ExtArea OwnerExtArea(const std::string& provider) {
  ByteVector value;
  const uint64_t size = provider.size();
  for (int shift = 56; shift >= 0; shift -= 8) {
    value.push_back(static_cast<uint8_t>(size >> shift));
  }
  value.insert(value.end(), provider.begin(), provider.end());
  return pp::ExtArea::FromEntries({pp::ExtArea::Entry{.type = kOwnerEntryType, .value = std::move(value)}}).value();
}

ByteVector InviteSignBytes(const RelayInvite& invite) {
  const auto relay_id = RelayId::Parse(invite.relay_id);
  if (!relay_id) {
    return {};
  }
  return SignedBytesWriter(kInviteDomain, kInviteVersion)
      .Raw(relay_id->raw())
      .Utf8(invite.provider)
      .Utf8(invite.invitee_account_id)
      .I64(invite.issued_at)
      .I64(invite.expires_at)
      .Finish(invite.ext);
}

Object InviteToJson(const RelayInvite& invite) {
  Object json;
  json.set("invite_version", int64_t{kInviteVersion});
  json.set("relay_id", invite.relay_id);
  json.set("provider", invite.provider);
  json.set("invitee_account_id", invite.invitee_account_id);
  json.set("issued_at", invite.issued_at);
  json.set("expires_at", invite.expires_at);
  WriteExtB64(json, invite.ext);
  json.set("signature", invite.signature);
  return json;
}

Roe<RelayInvite> InviteFromJson(const Object& json) {
  if (json.getIf<int64_t>("invite_version").value_or(0) != kInviteVersion) {
    return Error("an invite of a version this relay does not read");
  }
  RelayInvite invite;
  invite.relay_id = json.getString("relay_id").value_or("");
  invite.provider = json.getString("provider").value_or("");
  invite.invitee_account_id = json.getString("invitee_account_id").value_or("");
  const auto issued = json.getIf<int64_t>("issued_at");
  const auto expires = json.getIf<int64_t>("expires_at");
  invite.signature = json.getString("signature").value_or("");
  auto ext = ReadExtB64(json);
  if (invite.relay_id.empty() || invite.provider.empty() || invite.invitee_account_id.empty() || !issued || !expires ||
      invite.signature.empty() || !ext) {
    return Error("the invite's fields are malformed");
  }
  invite.issued_at = *issued;
  invite.expires_at = *expires;
  invite.ext = std::move(*ext);
  return invite;
}

Roe<RelayInvite> SignInvite(RelayInvite invite, const ByteVector& provider_secret_key) {
  const ByteVector bytes = InviteSignBytes(invite);
  if (bytes.empty()) {
    return Error("invite: the relay id does not parse");
  }
  auto signature = SignTyped(provider_secret_key, bytes);
  if (!signature) {
    return signature.error();
  }
  invite.signature = Base64Encode(*signature);
  return invite;
}

std::optional<RelayAnswer> CheckInvite(const RelayInvite& invite, const std::string& relay_id, const std::string& owner,
                                       const std::string& invitee, const std::string& owner_key_b64,
                                       const int64_t revoked_at, const int64_t now_ms) {
  const auto refuse = [](const std::string& why) { return RelayRefusal("invite_required", why); };
  if (invite.relay_id != relay_id) {
    return refuse("the invite is for another relay");
  }
  if (invite.provider != owner) {
    return refuse("the invite is not from this relay's owner");
  }
  if (invite.invitee_account_id != invitee) {
    return refuse("the invite is for another account");
  }
  if (invite.expires_at <= invite.issued_at || invite.expires_at - invite.issued_at > kMaxInviteLifetimeMs) {
    return refuse("the invite lasts longer than 90 days");
  }
  if (now_ms < invite.issued_at - 5 * 60 * 1000 || now_ms >= invite.expires_at) {
    return refuse("the invite is not valid now");
  }
  if (revoked_at != 0 && invite.issued_at <= revoked_at) {
    return refuse("the owner revoked this account's invite");
  }
  const TypedRead key = ReadTypedBlobB64(pp::BlobKind::kSignaturePublicKey, owner_key_b64, "owner key");
  const TypedRead signature = ReadTypedBlobB64(pp::BlobKind::kSignature, invite.signature, "invite signature");
  if (!key.ok() || !signature.ok() || !VerifyTyped(key, InviteSignBytes(invite), signature)) {
    return refuse("the invite's signature is not the owner's");
  }
  if (invite.ext.HasUnknownCritical({})) {
    return RelayRefusal("relay_upgrade_required", "the invite carries an entry this relay does not know");
  }
  return std::nullopt;
}

} // namespace pbr::relay
