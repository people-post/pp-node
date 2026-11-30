#pragma once

#include "domain/relay/RelayCalls.h"
#include "lib/net/certificate/RelayCertificate.h"

#include "common/Error.h"
#include "common/ExtArea.h"
#include "common/Value.h"
#include "foundation/crypto/CryptoTypes.h"

#include <cstdint>
#include <optional>
#include <string>
#include "common/PbrCompat.h"

/**
 * Who owns a node relay and who it admits (pp-specs contracts/relay/NODE_RELAY_RECORDS.md; projects/node-relay NR008,
 * NR011): the owner is named in the relay's certificate, and an invite signed with the owner's key admits an account.
 */
namespace pbr::relay {

/** The certificate's non-critical `owner` entry: `LenUtf8 provider id` (`account:…`). */
inline constexpr uint16_t kOwnerEntryType = 0x0004;
/** An invite lasts at most this long; the owner's app renews it with 30 days left. */
inline constexpr int64_t kMaxInviteLifetimeMs = 90LL * 24 * 60 * 60 * 1000;
inline constexpr char kInviteDomain[] = "pp-browser:relay-invite";
inline constexpr char kInviteRevokeDomain[] = "pp-browser:relay-invite-revoke";
inline constexpr uint8_t kInviteVersion = 1;

/** The relay's owner, from its certificate's `owner` entry; none when the certificate names none (or is malformed). */
std::optional<std::string> RelayOwner(const RelayCertificate& certificate);
/** The `owner` entry naming `provider`, for a certificate's extension area. */
pp::ExtArea OwnerExtArea(const std::string& provider);

/** An invite (NODE_RELAY_RECORDS.md § Invite). */
struct RelayInvite {
  std::string relay_id;
  std::string provider;
  std::string invitee_account_id;
  int64_t issued_at = 0;
  int64_t expires_at = 0;
  pp::ExtArea ext;
  /** Typed, base64. */
  std::string signature;
};

/**
 * `"pp-browser:relay-invite" 00 ‖ u8 1 ‖ 32 bytes relay id ‖ LenUtf8 provider ‖ LenUtf8 invitee_account_id ‖
 * i64 issued_at ‖ i64 expires_at ‖ ext area`. Empty when the relay id does not parse.
 */
ByteVector InviteSignBytes(const RelayInvite& invite);
/** The invite's JSON: `{invite_version: 1, relay_id, provider, invitee_account_id, issued_at, expires_at, ext_b64?, signature}`. */
Object InviteToJson(const RelayInvite& invite);
/** An invite from its JSON: its version (another: refused), its fields and area; the signature is not checked here. */
Roe<RelayInvite> InviteFromJson(const Object& json);
/** An invite signed with the provider's raw ML-DSA secret key (the owner's app does this; tests too). */
Roe<RelayInvite> SignInvite(RelayInvite invite, const ByteVector& provider_secret_key);

/**
 * Whether `invite` admits `invitee` to relay `relay_id` owned by `owner` at `now_ms`: its relay and provider are
 * these, it names the invitee, it lasts at most kMaxInviteLifetimeMs and holds at `now_ms`, it was issued after the
 * owner last revoked the invitee (`revoked_at`, 0 when never), and the provider's key (`owner_key_b64`, typed) signed
 * it. Every refusal is `invite_required` (403), saying why.
 */
std::optional<RelayAnswer> CheckInvite(const RelayInvite& invite, const std::string& relay_id, const std::string& owner,
                                       const std::string& invitee, const std::string& owner_key_b64, int64_t revoked_at,
                                       int64_t now_ms);

} // namespace pbr::relay
