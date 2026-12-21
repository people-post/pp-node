#pragma once

#include "node/relay/RelayCalls.h"

#include "common/ExtArea.h"
#include "common/Value.h"
#include "core/crypto/CryptoTypes.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/**
 * The owner reads its relay (pp-specs contracts/relay/OWNER_STATUS.md § The calls): `owner-status` signs account_id
 * (the owner) and i64 timestamp; `owner-members` account_id, LenUtf8 after and i64 timestamp.
 */
inline constexpr char kRelayOwnerStatusDomain[] = "pp-browser:relay-owner-status";
inline constexpr char kRelayOwnerMembersDomain[] = "pp-browser:relay-owner-members";

/** How far a signed call's `timestamp` may be from the relay's clock (the HTTPS relay's window). */
inline constexpr int64_t kSignedCallWindowMs = 5 * 60 * 1000;

/** One signed call's layout (pp-specs contracts/relay/PROTOCOL.md § Signed calls): its domain, who signs, its bytes. */
struct SignedCallSpec {
  /** The signing domain (`pp-browser:relay-api`, `pp-browser:relay-register`, …), for logs. */
  std::string domain;
  /**
   * The body key naming the account that signs (`requester_account_id`, `sender_account_id`, `account_id`); empty
   * for registration, where the body's own `public_key` signs and names the account.
   */
  std::string caller_key;
  /** The signed bytes from the body's fields for `audience` and `ext`; empty when a field is missing or malformed. */
  std::function<core::ByteVector(const Object& body, const std::string& audience, const pp::ExtArea& ext)> bytes;
};

/**
 * The spec of a relay call by its op name (`register`, `revoke`, `send`, `poll_inbox`, `watch`, `stream_history`,
 * `ack_inbox`, `clear_inbox`, `device_register`, `device_unregister`, `invite-revoke`, `receipt`, `claim`, `pay-quote`,
 * `owner-status`, `owner-members`); null for a call this relay does not check.
 */
const SignedCallSpec* RelaySignedCallSpec(std::string_view op);

/**
 * The key that must have signed the caller's call, as a typed signing public key in base64, or the refusal (the
 * account is not registered here, or its registration expired). Asked after the window, as the HTTPS relay asks.
 */
using CallerKey =
    std::function<std::variant<std::string, RelayAnswer>(const std::string& account_id, const Object& body)>;

/** A call that passed: who signed it, when, and its extension area (unknown non-critical entries kept). */
struct SignedCall {
  std::string account_id;
  int64_t timestamp = 0;
  pp::ExtArea ext;
};

/** The check's outcome: the call, or the answer refusing it. */
struct SignedCallCheck {
  std::optional<SignedCall> call;
  RelayAnswer refusal;
  bool ok() const { return call.has_value(); }
};

/**
 * Checks a signed call's body in PROTOCOL.md's order, answering as the HTTPS relay answers:
 *   1. `sign_version`: none or older `client_upgrade_required` (426), newer or not a number `relay_upgrade_required`;
 *   2. `audience` not `audience` (this relay's PeerId): `wrong_audience` (401);
 *   3. the fields and `ext_b64` (malformed: 400), the typed blobs' algorithm ids (unknown: `relay_upgrade_required`);
 *   4. the window (`timestamp` more than kSignedCallWindowMs from `now_ms`: 401);
 *   5. the caller's key (`key`: its refusal as given; registration and `pay-quote`: the body's own key, which names
 *      the account);
 *   6. the signature over the bytes built with `audience` (401);
 *   7. an unknown critical entry: `relay_upgrade_required`. Unknown body keys and non-critical entries are ignored.
 */
SignedCallCheck CheckSignedCall(const SignedCallSpec& spec, const Object& body, const std::string& audience,
                                int64_t now_ms, const CallerKey& key);

} // namespace pp::node::relay
