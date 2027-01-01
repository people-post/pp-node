// Who a node relay admits (pp-specs contracts/relay/NODE_RELAY_RECORDS.md; projects/node-relay NR008): its owner, named
// by its certificate, without an invite; every other account with one the owner signed, once: a member registers again
// and renews without one (2026-12-21); the owner's revoke leaves the invitee collect-only until a newer invite.

#include "node/relay/RelayRegistrations.h"
#include "node/relay/RelayService.h"

#include "common/ValueJson.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/HybridKem.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/SignedBytes.h"
#include "core/crypto/TypedBlob.h"
#include "core/net/RegistrationSignPayload.h"
#include "core/net/RelayOwner.h"
#include "core/net/RelaySignBytes.h"
#include "core/net/certificate/NodeRelayRecords.h"
#include "core/net/certificate/RelayCertificate.h"
#include "core/net/certificate/RelayOwnership.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>

#include "node/Names.h"

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

using namespace pp::node;
namespace fs = std::filesystem;

namespace {

constexpr int64_t kNow = 1796169600000; // 2026-12-02
constexpr int64_t kDay = 24LL * 60 * 60 * 1000;
constexpr char kAudience[] = "QmTheRelaysPeerId";

/** An account: its signing key and KEM key from seeds. */
struct Account {
  core::MlDsaKeyPair signing;
  std::string public_key; // typed, base64
  std::string kem;        // typed, base64
  std::string id;

  explicit Account(const uint8_t seed) {
    signing = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, seed)).value();
    public_key = Base64Encode(TypedSigningPublicKey(signing.public_key).value());
    const auto kem_pair = HybridKem::GenerateKeyPairFromSeed(core::ByteVector(64, seed)).value();
    kem = Base64Encode(TypedKemPublicKey(kem_pair.public_key).value());
    id = AccountIdFromMlDsaPublicKey(signing.public_key).value();
  }
  std::string Sign(const core::ByteVector& bytes) const {
    return Base64Encode(SignTyped(signing.secret_key, bytes).value());
  }
};

void Envelope(Object& body, const int64_t timestamp, const std::string& signature) {
  body.set("sign_version", int64_t{4});
  body.set("audience", kAudience);
  body.set("timestamp", timestamp);
  body.set("signature", signature);
}

class RelayRegistrationsTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    const auto op = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, 0x41)).value();
    relay_id_ = MakeOperatorSet(1, {TypedSigningPublicKey(op.public_key).value()})->Id().ToString();
    Make(owner_.id);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }
  void Make(const std::optional<std::string>& owner, const std::string& relay_id = "-", const int64_t owner_since = 0) {
    auto store = relay::RegistrationStore::Open(dir_.string(), [this] { return now_; });
    ASSERT_TRUE(store) << store.error().message;
    store_ = std::shared_ptr<relay::RegistrationStore>(std::move(*store));
    registrations_ = std::make_unique<relay::RelayRegistrations>(
        store_, relay::RelayRegistrations::Options{.audience = kAudience,
                                                   .relay_id = relay_id == "-" ? relay_id_ : relay_id,
                                                   .owner = owner,
                                                   .owner_since_ms = owner_since,
                                                   .clock = [this] { return now_; }});
    router_ = relay::RelayCallRouter{};
    registrations_->AddCalls(router_);
  }
  relay::RelayAnswer Call(const std::string& op, const Object& body) {
    Object frame;
    frame.set("op", op);
    frame.set("body", body);
    const std::string text = DumpJson(frame);
    return router_.Route("QmCaller", {text.begin(), text.end()});
  }
  /** register_start, then register signed by `account`, with `invite` when given. */
  relay::RelayAnswer Register(const Account& account, const std::optional<RelayInvite>& invite = {}) {
    Object start;
    start.set("public_key", account.public_key);
    start.set("kem_public_key_b64", account.kem);
    start.set("nickname", "n");
    const auto started = Call("register_start", start);
    EXPECT_EQ(started.status, 200) << started.body.getString("error").value_or("");
    const std::string challenge = started.body.getString("challenge").value_or("");
    Object body;
    body.set("challenge", challenge);
    body.set("public_key", account.public_key);
    body.set("kem_public_key_b64", account.kem);
    body.set("nickname", "n");
    if (invite) {
      body.set("invite", RelayInviteToJson(*invite));
    }
    Envelope(body, now_,
             account.Sign(BuildRegistrationSignBytes(kAudience, challenge, account.public_key, account.kem, now_)));
    return Call("register", body);
  }
  /** register with `invite` as JSON, as a client sends it. */
  relay::RelayAnswer RegisterWith(const Account& account, const Object& invite) {
    Object start;
    start.set("public_key", account.public_key);
    start.set("kem_public_key_b64", account.kem);
    const std::string challenge = Call("register_start", start).body.getString("challenge").value_or("");
    Object body;
    body.set("challenge", challenge);
    body.set("public_key", account.public_key);
    body.set("kem_public_key_b64", account.kem);
    body.set("invite", invite);
    Envelope(body, now_,
             account.Sign(BuildRegistrationSignBytes(kAudience, challenge, account.public_key, account.kem, now_)));
    return Call("register", body);
  }
  RelayInvite Invite(const Account& invitee, const int64_t issued_at, const int64_t lasts = 90 * kDay) {
    RelayInvite invite;
    invite.relay_id = RelayId::Parse(relay_id_).value();
    invite.provider = owner_.id;
    invite.invitee_account_id = invitee.id;
    invite.issued_at = issued_at;
    invite.expires_at = issued_at + lasts;
    return Sign(invite);
  }
  /** `invite` signed by the owner, as its fields are. */
  RelayInvite Sign(const RelayInvite& invite) const {
    const core::ByteVector secret = owner_.signing.secret_key;
    return SignRelayInvite(invite,
                           [secret](const core::ByteVector& bytes) -> Roe<std::string> {
                             return Base64Encode(SignTyped(secret, bytes).value());
                           })
        .value();
  }
  /** `invite-revoke` from `by`, signed at `signed_at` (the caller's clock; this relay's when not given). */
  relay::RelayAnswer RevokeInvite(const Account& by, const Account& invitee, const int64_t delete_mail,
                                  const std::optional<int64_t> signed_at = std::nullopt) {
    const int64_t at = signed_at.value_or(now_);
    Object body;
    body.set("account_id", by.id);
    body.set("invitee_account_id", invitee.id);
    body.set("delete_mail", delete_mail);
    Envelope(body, at,
             by.Sign(BuildRelayCallBytes("pp-browser:relay-invite-revoke", kAudience, {}, [&](SignedBytesWriter& out) {
               out.Utf8(by.id).Utf8(invitee.id).U8(static_cast<uint8_t>(delete_mail)).I64(at);
             })));
    return Call("invite-revoke", body);
  }

  fs::path dir_ =
      fs::temp_directory_path() /
      ("pp-relay-registrations-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  int64_t now_ = kNow;
  std::string relay_id_;
  Account owner_{0x01};
  Account friend_{0x02};
  Account stranger_{0x03};
  /** An owner call (OWNER_STATUS.md § The calls) from `by`: `owner-members` with `after`, else `owner-status`. */
  Object OwnerCall(const Account& by, const std::optional<std::string>& after = std::nullopt) const {
    Object body;
    body.set("account_id", by.id);
    if (after) {
      body.set("after", *after);
    }
    const char* domain = after ? "pp-browser:relay-owner-members" : "pp-browser:relay-owner-status";
    Envelope(body, now_, by.Sign(BuildRelayCallBytes(domain, kAudience, {}, [&](SignedBytesWriter& out) {
      out.Utf8(by.id);
      if (after) {
        out.Utf8(*after);
      }
      out.I64(now_);
    })));
    return body;
  }
  /** `owner-members`' page after `after`, as the relay answers it (no payment: this relay takes none). */
  Object Members(const std::string& after = "") const {
    const auto answer = relay::OwnerMembersAnswer(*registrations_, nullptr, now_, OwnerCall(owner_, after));
    EXPECT_EQ(answer.status, 200);
    return answer.body;
  }
  /** The rows of a `Members` page, by account. */
  static std::map<std::string, Object> Rows(const Object& page) {
    std::map<std::string, Object> rows;
    if (const auto list = page.getArray("members")) {
      for (const auto& item : list->elements) {
        if (const auto* row = std::get_if<ObjectPtr>(&item)) {
          rows[(*row)->getString("account_id").value_or("")] = **row;
        }
      }
    }
    return rows;
  }

  std::shared_ptr<relay::RegistrationStore> store_;
  std::unique_ptr<relay::RelayRegistrations> registrations_;
  relay::RelayCallRouter router_;
};

} // namespace

TEST_F(RelayRegistrationsTest, TheOwnerRegistersWithoutAnInviteForNinetyDays) {
  const auto answer = Register(owner_);
  ASSERT_EQ(answer.status, 200) << answer.body.getString("error").value_or("");
  EXPECT_EQ(answer.body.getString("account_id").value_or(""), owner_.id);
  EXPECT_FALSE(answer.body.getString("registration_id").value_or("").empty());
  EXPECT_TRUE(registrations_->TakesMail(owner_.id));
  EXPECT_EQ(registrations_->Find(owner_.id)->expires_at_ms, kNow + 90 * kDay);
  const auto key = registrations_->Keys()(owner_.id, Object{});
  ASSERT_TRUE(std::holds_alternative<std::string>(key));
  EXPECT_EQ(std::get<std::string>(key), owner_.public_key);
}

TEST_F(RelayRegistrationsTest, AnyoneElseNeedsTheOwnersInvite) {
  EXPECT_EQ(Register(friend_).code, "invite_required");
  ASSERT_EQ(Register(owner_).status, 200);
  EXPECT_EQ(Register(friend_).code, "invite_required") << "still none";

  const auto admitted = Register(friend_, Invite(friend_, kNow - kDay, 30 * kDay));
  ASSERT_EQ(admitted.status, 200) << admitted.body.getString("error").value_or("");
  EXPECT_EQ(registrations_->Find(friend_.id)->expires_at_ms, kNow + 29 * kDay) << "no longer than its invite";

  EXPECT_EQ(Register(stranger_, Invite(friend_, kNow)).code, "invite_required") << "another's invite";
  auto forged = Invite(stranger_, kNow);
  forged.signature = Invite(friend_, kNow).signature;
  EXPECT_EQ(Register(stranger_, forged).code, "invite_required") << "not the owner's signature";
  EXPECT_EQ(Register(stranger_, Invite(stranger_, kNow, 91 * kDay)).code, "invite_required") << "over 90 days";
}

TEST_F(RelayRegistrationsTest, BeforeItsOwnerRegistersAnInviteCannotBeChecked) {
  EXPECT_EQ(Register(friend_, Invite(friend_, kNow)).code, "invite_required");
}

TEST_F(RelayRegistrationsTest, AChallengeIsUsedOnceAndMatchesItsKeys) {
  Object start;
  start.set("public_key", owner_.public_key);
  start.set("kem_public_key_b64", owner_.kem);
  const std::string challenge = Call("register_start", start).body.getString("challenge").value_or("");
  Object body;
  body.set("challenge", challenge);
  body.set("public_key", owner_.public_key);
  body.set("kem_public_key_b64", owner_.kem);
  Envelope(body, now_,
           owner_.Sign(BuildRegistrationSignBytes(kAudience, challenge, owner_.public_key, owner_.kem, now_)));
  ASSERT_EQ(Call("register", body).status, 200);
  const auto again = Call("register", body);
  EXPECT_EQ(again.status, 400) << "the challenge is used";
  EXPECT_TRUE(again.code.empty());

  now_ += 6 * 60 * 1000; // past a new challenge's 5 minutes
  const std::string late = Call("register_start", start).body.getString("challenge").value_or("");
  now_ += 6 * 60 * 1000;
  body.set("challenge", late);
  body.set("timestamp", now_);
  body.set("signature", owner_.Sign(BuildRegistrationSignBytes(kAudience, late, owner_.public_key, owner_.kem, now_)));
  EXPECT_EQ(Call("register", body).status, 400) << "expired";
}

TEST_F(RelayRegistrationsTest, TheOwnersRevokeLeavesTheInviteeCollectOnlyUntilANewerInvite) {
  ASSERT_EQ(Register(owner_).status, 200);
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow - kDay)).status, 200);
  std::string revoked;
  bool deleted = true;
  registrations_->AddOnInviteRevoked([&](const std::string& invitee, const bool delete_mail) {
    revoked = invitee;
    deleted = delete_mail;
  });
  int told_second = 0; // each service that keeps things for accounts adds its own
  registrations_->AddOnInviteRevoked([&](const std::string&, const bool) { ++told_second; });
  const auto not_the_owner = RevokeInvite(friend_, owner_, 0);
  EXPECT_EQ(not_the_owner.status, 403) << "only the owner revokes";
  EXPECT_EQ(not_the_owner.code, "owner_only");
  const auto answer = RevokeInvite(owner_, friend_, 0);
  ASSERT_EQ(answer.status, 200) << answer.body.getString("error").value_or("");
  EXPECT_EQ(revoked, friend_.id);
  EXPECT_FALSE(deleted) << "collect-only: its waiting mail stays";
  EXPECT_EQ(told_second, 1);
  EXPECT_FALSE(registrations_->TakesMail(friend_.id));
  EXPECT_TRUE(registrations_->Find(friend_.id).has_value()) << "it can still collect";

  now_ += 1000;
  EXPECT_EQ(Register(friend_, Invite(friend_, kNow - kDay)).code, "invite_required") << "the revoked invite";
  ASSERT_EQ(Register(friend_, Invite(friend_, now_)).status, 200) << "a newer one admits again";
  EXPECT_TRUE(registrations_->TakesMail(friend_.id));
  EXPECT_EQ(RevokeInvite(owner_, owner_, 1).status, 400) << "the owner's own account needs no invite";
}

// A revoke is recorded at its signed time, the owner's own stamp, and an invite is refused when its issued_at is at
// or before it: the owner's stamps are compared with each other only. On a device that runs ahead, an invite it signed
// before the revoke is refused after it, and one it signs after admits.
TEST_F(RelayRegistrationsTest, OnADeviceAheadAnInviteBeforeTheRevokeIsRefusedAndOneAfterAdmits) {
  constexpr int64_t kAhead = 3 * 60 * 1000; // the owner's device, inside the signed-call window
  ASSERT_EQ(Register(owner_).status, 200);
  const RelayInvite before = Invite(friend_, kNow + kAhead - 60 * 1000); // a minute before the revoke, its clock
  ASSERT_EQ(RevokeInvite(owner_, friend_, 0, kNow + kAhead).status, 200);
  EXPECT_EQ(store_->RevokedAt(friend_.id).value(), kNow + kAhead) << "the signed time";

  now_ += 1000;
  EXPECT_EQ(Register(friend_, before).code, "invite_required") << "signed before the revoke";
  EXPECT_EQ(Register(friend_, Invite(friend_, kNow + kAhead)).code, "invite_required") << "signed at it";
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow + kAhead + 1)).status, 200) << "signed after it";
  EXPECT_TRUE(registrations_->TakesMail(friend_.id));
  EXPECT_FALSE(registrations_->Revoked(friend_.id));
}

// On a device that runs behind, the same: an invite it signs after the revoke admits, though it is still before this
// relay's clock. What is recorded is the signed time alone, wherever this relay's clock stands.
TEST_F(RelayRegistrationsTest, OnADeviceBehindAnInviteAfterTheRevokeAdmitsThoughBeforeTheRelaysClock) {
  constexpr int64_t kBehind = 3 * 60 * 1000;
  ASSERT_EQ(Register(owner_).status, 200);
  now_ = kNow + 60 * 1000; // this relay's clock, further ahead of the device than the call's signed time
  ASSERT_EQ(RevokeInvite(owner_, friend_, 0, kNow - kBehind).status, 200);
  EXPECT_EQ(store_->RevokedAt(friend_.id).value(), kNow - kBehind) << "the signed time, not this relay's";

  EXPECT_EQ(Register(friend_, Invite(friend_, kNow - kBehind - 1)).code, "invite_required") << "signed before";
  EXPECT_EQ(Register(friend_, Invite(friend_, kNow - kBehind)).code, "invite_required") << "signed at it";
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow - kBehind + 1)).status, 200) << "signed after, before our clock";
  EXPECT_FALSE(registrations_->Revoked(friend_.id));
}

// A second revoke signed on a device behind the first's does not move the record back: an invite between the two is
// still refused.
TEST_F(RelayRegistrationsTest, ASecondRevokeSignedBehindTheFirstLeavesTheFirst) {
  constexpr int64_t kSkew = 3 * 60 * 1000;
  ASSERT_EQ(Register(owner_).status, 200);
  ASSERT_EQ(RevokeInvite(owner_, friend_, 0, kNow + kSkew).status, 200);
  now_ += 1000;
  ASSERT_EQ(RevokeInvite(owner_, friend_, 0, kNow - kSkew).status, 200);
  EXPECT_EQ(store_->RevokedAt(friend_.id).value(), kNow + kSkew) << "a second revoke never lowers it";
  EXPECT_EQ(Register(friend_, Invite(friend_, kNow + 60 * 1000)).code, "invite_required") << "between the two";
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow + kSkew + 1)).status, 200);
}

// What the operator's remove records (RelayOperatorCommand: this relay's clock plus the invite skew, RelayOperatorTest)
// ends every invite the relay could have taken until then: one held from after the invite that admitted it, one
// signed on a device ahead; an invite issued past it admits.
TEST_F(RelayRegistrationsTest, AfterTheOperatorsRemoveOnlyAnInviteIssuedPastItAdmits) {
  ASSERT_EQ(Register(owner_).status, 200);
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow - kDay)).status, 200);
  const RelayInvite later = Invite(friend_, kNow - 1000);                         // held before the remove
  const RelayInvite ahead = Invite(friend_, kNow + 3 * 60 * 1000);                // a device 3 minutes ahead
  ASSERT_TRUE(store_->PutRevocation(friend_.id, now_ + kRelayInviteClockSkewMs)); // the remove, as the operator runs it
  ASSERT_TRUE(store_->SetCollectOnly(friend_.id));

  now_ += 1000;
  EXPECT_EQ(Register(friend_, later).code, "invite_required");
  EXPECT_EQ(Register(friend_, ahead).code, "invite_required");
  EXPECT_EQ(Register(friend_, Invite(friend_, kNow + kRelayInviteClockSkewMs)).code, "invite_required");
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow + kRelayInviteClockSkewMs + 1)).status, 200);
  EXPECT_TRUE(registrations_->TakesMail(friend_.id));
}

// A revoke ends only what its stamp reaches. The same revoke arriving again inside the signed-call window (or a second
// device's late one) after the account came back on an invite issued after it leaves that registration alone: it
// takes mail, and nothing is told to drop what it keeps.
TEST_F(RelayRegistrationsTest, ARevokeArrivingAgainLeavesARegistrationAdmittedAfterIt) {
  ASSERT_EQ(Register(owner_).status, 200);
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow - kDay)).status, 200);
  int told = 0;
  registrations_->AddOnInviteRevoked([&](const std::string&, const bool) { ++told; });
  ASSERT_EQ(RevokeInvite(owner_, friend_, 1, kNow).status, 200);
  EXPECT_EQ(told, 1);
  EXPECT_FALSE(registrations_->TakesMail(friend_.id));

  now_ += 1000;
  ASSERT_EQ(Register(friend_, Invite(friend_, now_)).status, 200) << "a newer invite admits again";
  now_ += 1000;
  ASSERT_EQ(RevokeInvite(owner_, friend_, 1, kNow).status, 200) << "the same revoke, again";
  EXPECT_TRUE(registrations_->TakesMail(friend_.id)) << "admitted after the revoke's stamp";
  EXPECT_FALSE(registrations_->Revoked(friend_.id));
  EXPECT_EQ(told, 1) << "nothing told to drop its mail";
}

// The relay holds membership (NR008): a member registers again with no invite, 90 days at a time; an invite it still
// sends is not read.
TEST_F(RelayRegistrationsTest, AMemberRegistersAgainWithoutAnInvite) {
  ASSERT_EQ(Register(owner_).status, 200);
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow, 10 * kDay)).status, 200);
  const int64_t admitted = registrations_->Find(friend_.id)->registered_at_ms;

  now_ = kNow + 8 * kDay;
  const auto again = Register(friend_);
  ASSERT_EQ(again.status, 200) << again.body.getString("error").value_or("");
  EXPECT_EQ(registrations_->Find(friend_.id)->expires_at_ms, now_ + 90 * kDay) << "past the invite's end";
  EXPECT_EQ(registrations_->Find(friend_.id)->registered_at_ms, admitted) << "when the relay admitted it, kept";

  now_ = kNow + 20 * kDay; // the invite is over
  auto wrong = Invite(stranger_, kNow - 200 * kDay, kDay);
  wrong.signature = "not a signature";
  ASSERT_EQ(Register(friend_, wrong).status, 200) << "an invite a member sends is not read";
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow, 10 * kDay)).status, 200) << "nor its own, ended";
}

// A lapse (unrenewed past its end, or the account's own revoke) or the owner's revoke makes it a newcomer.
TEST_F(RelayRegistrationsTest, ALapsedOrRevokedMemberNeedsAnInviteAgain) {
  ASSERT_EQ(Register(owner_).status, 200);
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow, 30 * kDay)).status, 200);
  now_ = kNow + 31 * kDay;
  EXPECT_EQ(Register(friend_).code, "invite_required") << "ran out";
  ASSERT_EQ(Register(friend_, Invite(friend_, now_)).status, 200);

  ASSERT_EQ(RevokeInvite(owner_, friend_, 0).status, 200);
  now_ += 1000;
  EXPECT_EQ(Register(friend_).code, "invite_required") << "revoked";
  EXPECT_TRUE(registrations_->Revoked(friend_.id));
  ASSERT_EQ(Register(friend_, Invite(friend_, now_)).status, 200);
  EXPECT_FALSE(registrations_->Revoked(friend_.id));
}

// A new owner keeps no member it didn't admit: since when it owns the relay, by the relay's clock.
TEST_F(RelayRegistrationsTest, ANewOwnerKeepsNoMemberItDidNotAdmit) {
  ASSERT_EQ(Register(owner_).status, 200);
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow)).status, 200);
  now_ = kNow + kDay;
  Make(owner_.id, "-", now_); // the same store, owned since now
  EXPECT_EQ(Register(friend_).code, "invite_required") << "admitted under the owner before";
  EXPECT_TRUE(registrations_->Revoked(friend_.id)) << "one state: as the owner's revoke leaves it";
  EXPECT_FALSE(registrations_->TakesMail(friend_.id)) << "collects what waits, takes no new mail";
  EXPECT_TRUE(registrations_->Find(friend_.id).has_value()) << "held until it ends";
  ASSERT_EQ(Register(owner_).status, 200) << "the owner needs none";

  now_ += 1000;
  ASSERT_EQ(Register(friend_, Invite(friend_, now_)).status, 200);
  EXPECT_EQ(registrations_->Find(friend_.id)->registered_at_ms, now_) << "admitted again: when, reset";
  now_ += kDay;
  EXPECT_EQ(Register(friend_).status, 200) << "a member of this owner";
}

TEST_F(RelayRegistrationsTest, RevokeRemovesOnlyTheRegistrationItNames) {
  const auto answer = Register(owner_);
  const std::string id = answer.body.getString("registration_id").value_or("");
  const auto revoke = [&](const std::string& registration_id) {
    Object body;
    body.set("account_id", owner_.id);
    body.set("registration_id", registration_id);
    Envelope(body, now_, owner_.Sign(BuildAccountRevokeSignBytes(kAudience, owner_.id, registration_id, now_)));
    return Call("revoke", body);
  };
  EXPECT_EQ(revoke("an-older-one").code, "registration_mismatch");
  EXPECT_EQ(revoke(id).status, 200);
  EXPECT_FALSE(registrations_->Find(owner_.id).has_value());
  EXPECT_EQ(revoke(id).code, "not_registered");
}

TEST_F(RelayRegistrationsTest, AnAccountsKeysAreServedWhileItIsRegistered) {
  ASSERT_EQ(Register(owner_).status, 200);
  Object ask;
  ask.set("account_id", owner_.id);
  const auto answer = Call("account_card", ask);
  ASSERT_EQ(answer.status, 200);
  EXPECT_EQ(answer.body.getString("signing_public_key_b64").value_or(""), owner_.public_key);
  EXPECT_EQ(answer.body.getString("kem_public_key_b64").value_or(""), owner_.kem);
  ask.set("account_id", friend_.id);
  EXPECT_EQ(Call("account_card", ask).code, "not_registered");
  now_ += 91 * kDay;
  EXPECT_EQ(registrations_->Keys()(owner_.id, Object{}).index(), 1u) << "expired";
}

TEST_F(RelayRegistrationsTest, WithoutAnOwnerOrACertificateNobodyRegisters) {
  Make(std::nullopt);
  EXPECT_EQ(Register(owner_).code, "invite_required");
  Make(owner_.id, "");
  Object start;
  start.set("public_key", owner_.public_key);
  start.set("kem_public_key_b64", owner_.kem);
  EXPECT_EQ(Call("register_start", start).code, "relay_identity_unavailable");
}

// projects/node-relay NR011: the invite moved onto pp-cpp-core's codec (NODE_RELAY_RECORDS.md § Invite) with the same
// bytes, so an invite the owner's app signed for pp-node's own encoding (#13) still admits. The hex is what that
// encoding signed for this relay (operator 0x41), owner 0x01 and invitee 0x02, issued kNow for 90 days: with an empty
// area, and with one unknown non-critical entry (0x0042, ca fe).
TEST_F(RelayRegistrationsTest, AnInviteSignedBeforeCoresCodecStillAdmits) {
  constexpr char kEmptyArea[] =
      "70702d62726f777365723a72656c61792d696e7669746500011ed3b60aa26fcba655a95fa8dc0aa57da5f0fbe5caf9d152e1"
      "9a90760cccf9a900000000000000336163636f756e743a6a42767446385a6f6b7153454364475570396a2d6b596466794453"
      "63566844702d77345277425f5838383800000000000000336163636f756e743a45735565534477467967766678447a4e5832"
      "304c716177546e612d4465534c723375725755724379776838000001a2340d0c00000001a4038964000000000000000000";
  constexpr char kOneEntry[] =
      "70702d62726f777365723a72656c61792d696e7669746500011ed3b60aa26fcba655a95fa8dc0aa57da5f0fbe5caf9d152e1"
      "9a90760cccf9a900000000000000336163636f756e743a6a42767446385a6f6b7153454364475570396a2d6b596466794453"
      "63566844702d77345277425f5838383800000000000000336163636f756e743a45735565534477467967766678447a4e5832"
      "304c716177546e612d4465534c723375725755724379776838000001a2340d0c00000001a403896400000000000000000800"
      "4200000002cafe";
  ASSERT_EQ(relay_id_, "relay:HtO2CqJvy6ZVqV-o3AqlfaXw--XK-dFS4ZqQdgzM-ak");
  RelayInvite invite = Invite(friend_, kNow);
  EXPECT_EQ(BytesToHex(RelayInviteSignedBytes(invite)), kEmptyArea);
  invite.ext = pp::ExtArea::FromEntries({pp::ExtArea::Entry{.type = 0x0042, .value = {0xca, 0xfe}}}).value();
  EXPECT_EQ(BytesToHex(RelayInviteSignedBytes(invite)), kOneEntry);

  // The JSON as pp-node's InviteToJson wrote it, signed over those bytes.
  Object old;
  old.set("invite_version", int64_t{1});
  old.set("relay_id", relay_id_);
  old.set("provider", owner_.id);
  old.set("invitee_account_id", friend_.id);
  old.set("issued_at", kNow);
  old.set("expires_at", kNow + 90 * kDay);
  old.set("signature", owner_.Sign(HexToBytes(kEmptyArea).value()));
  ASSERT_EQ(Register(owner_).status, 200);
  Object start;
  start.set("public_key", friend_.public_key);
  start.set("kem_public_key_b64", friend_.kem);
  const std::string challenge = Call("register_start", start).body.getString("challenge").value_or("");
  Object body;
  body.set("challenge", challenge);
  body.set("public_key", friend_.public_key);
  body.set("kem_public_key_b64", friend_.kem);
  body.set("invite", old);
  Envelope(body, now_,
           friend_.Sign(BuildRegistrationSignBytes(kAudience, challenge, friend_.public_key, friend_.kem, now_)));
  const auto answer = Call("register", body);
  EXPECT_EQ(answer.status, 200) << answer.body.getString("error").value_or("");
}

// NODE_RELAY_RECORDS.md § Invite: an invite made by a newer app (a newer `invite_version`, an unknown signature
// algorithm, an unknown critical entry) is "update the relay", `relay_upgrade_required`, as the receiver's order says;
// any other refusal stays `invite_required`.
TEST_F(RelayRegistrationsTest, AnInviteFromANewerAppAsksForARelayUpgrade) {
  ASSERT_EQ(Register(owner_).status, 200);
  const auto with = [&](const std::function<void(Object&)>& change) {
    Object json = RelayInviteToJson(Invite(friend_, kNow));
    change(json);
    return RegisterWith(friend_, json);
  };
  EXPECT_EQ(with([](Object& json) { json.set("invite_version", int64_t{2}); }).code, "relay_upgrade_required");
  EXPECT_EQ(with([](Object& json) {
              auto signature = Base64Decode(json.getString("signature").value_or("")).value();
              signature[0] = 0x7f; // an algorithm id this relay does not know
              json.set("signature", Base64Encode(signature));
            }).code,
            "relay_upgrade_required");
  RelayInvite critical = Invite(friend_, kNow);
  critical.ext = pp::ExtArea::FromEntries({pp::ExtArea::Entry{.type = 0x8042, .value = {0xca, 0xfe}}}).value();
  EXPECT_EQ(RegisterWith(friend_, RelayInviteToJson(Sign(critical))).code, "relay_upgrade_required");

  EXPECT_EQ(with([](Object& json) { json.erase("invite_version"); }).code, "invite_required") << "an older app's";
  EXPECT_EQ(with([](Object& json) { json.set("provider", ""); }).code, "invite_required") << "malformed";
  EXPECT_EQ(with([](Object& json) {
              auto signature = Base64Decode(json.getString("signature").value_or("")).value();
              signature.back() ^= 0x01;
              json.set("signature", Base64Encode(signature));
            }).code,
            "invite_required")
      << "forged";
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow)).status, 200);
}

TEST(RelayOwnerTest, TheOwnerEntryReadsBack) {
  core::RelayCertificate certificate;
  certificate.body.ext = WithRelayOwner({}, "account:abc").value();
  EXPECT_EQ(RelayCertificateOwner(certificate), "account:abc");
  EXPECT_FALSE(RelayCertificateOwner(core::RelayCertificate{}).has_value());
}

// OWNER_STATUS.md § The calls: only the relay's owner reads it; another caller is `owner_only` before its key is looked
// up, and the owner's call is checked as every signed call is.
TEST_F(RelayRegistrationsTest, OnlyTheOwnerReadsItsRelay) {
  ASSERT_EQ(Register(owner_).status, 200);
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow)).status, 200);
  EXPECT_TRUE(registrations_->CheckOwnerCall("owner-status", OwnerCall(owner_)).ok());
  EXPECT_TRUE(registrations_->CheckOwnerCall("owner-members", OwnerCall(owner_, "")).ok());

  const auto member = registrations_->CheckOwnerCall("owner-status", OwnerCall(friend_)).refusal;
  EXPECT_EQ(member.status, 403);
  EXPECT_EQ(member.code, "owner_only");
  EXPECT_EQ(registrations_->CheckOwnerCall("owner-members", OwnerCall(stranger_, "")).refusal.code, "owner_only")
      << "registered or not";

  Object forged = OwnerCall(owner_);
  forged.set("signature", OwnerCall(friend_).getString("signature").value_or(""));
  EXPECT_EQ(registrations_->CheckOwnerCall("owner-status", forged).refusal.status, 401) << "the owner's call, forged";
  Object moved = OwnerCall(owner_, "");
  moved.set("after", friend_.id);
  EXPECT_EQ(registrations_->CheckOwnerCall("owner-members", moved).refusal.status, 401) << "`after` is signed";
  Object no_after = OwnerCall(owner_, "");
  no_after.erase("after");
  EXPECT_EQ(registrations_->CheckOwnerCall("owner-members", no_after).refusal.status, 400);

  Make(std::nullopt);
  EXPECT_EQ(registrations_->CheckOwnerCall("owner-status", OwnerCall(owner_)).refusal.code, "owner_only")
      << "a relay naming no owner";
}

// OWNER_STATUS.md § `owner-members`: each registration that holds, with its standing: the owner, a member, one the
// owner removed, one admitted before the owner owned the relay (removed wins); none past its end.
TEST_F(RelayRegistrationsTest, TheOwnerReadsEachRegistrationsStanding) {
  ASSERT_EQ(Register(owner_).status, 200);
  ASSERT_EQ(Register(friend_, Invite(friend_, kNow)).status, 200);
  ASSERT_EQ(Register(stranger_, Invite(stranger_, kNow)).status, 200);
  ASSERT_EQ(RevokeInvite(owner_, stranger_, 0).status, 200);

  Object page = Members();
  EXPECT_EQ(page.getIf<int64_t>("schema_version").value_or(0), 1);
  EXPECT_EQ(page.getIf<int64_t>("checked_at").value_or(0), now_);
  EXPECT_FALSE(page.getString("next_after").has_value()) << "the last page";
  auto rows = Rows(page);
  ASSERT_EQ(rows.size(), 3u);
  EXPECT_EQ(rows[owner_.id].getString("standing").value_or(""), "owner");
  EXPECT_FALSE(rows[owner_.id].getString("revoked_why").has_value());
  EXPECT_EQ(rows[friend_.id].getString("standing").value_or(""), "member");
  EXPECT_EQ(rows[friend_.id].getIf<int64_t>("registered_at").value_or(0), kNow);
  EXPECT_EQ(rows[friend_.id].getIf<int64_t>("expires_at").value_or(0), registrations_->Find(friend_.id)->expires_at_ms);
  EXPECT_EQ(rows[friend_.id].getObject("payment"), nullptr) << "a relay taking no payment";
  EXPECT_EQ(rows[stranger_.id].getString("standing").value_or(""), "revoked");
  EXPECT_EQ(rows[stranger_.id].getString("revoked_why").value_or(""), "removed");
  // The app reads the page with core's reader (pp-cpp-core RelayOwner.h).
  const auto read = RelayOwnerMembersPageFromJson(page);
  ASSERT_TRUE(read) << read.error().message;
  EXPECT_EQ(read->checked_at, now_);
  EXPECT_TRUE(read->next_after.empty());
  ASSERT_EQ(read->members.size(), 3u);
  for (const RelayOwnerMember& member : read->members) {
    if (member.account_id == stranger_.id) {
      EXPECT_EQ(member.standing, RelayMemberStanding::kRevoked);
      EXPECT_EQ(member.revoked_why, RelayRevokedWhy::kRemoved);
    } else {
      EXPECT_EQ(member.standing,
                member.account_id == owner_.id ? RelayMemberStanding::kOwner : RelayMemberStanding::kMember);
      EXPECT_FALSE(member.revoked_why);
    }
    EXPECT_EQ(member.registered_at, registrations_->Find(member.account_id)->registered_at_ms);
    EXPECT_FALSE(member.payment);
  }

  now_ = kNow + kDay;
  Make(owner_.id, "-", now_); // owned since now
  rows = Rows(Members());
  ASSERT_EQ(rows.size(), 3u);
  EXPECT_EQ(rows[owner_.id].getString("standing").value_or(""), "owner");
  EXPECT_EQ(rows[friend_.id].getString("standing").value_or(""), "revoked");
  EXPECT_EQ(rows[friend_.id].getString("revoked_why").value_or(""), "previous_owner");
  EXPECT_EQ(rows[stranger_.id].getString("revoked_why").value_or(""), "removed") << "removed wins";

  now_ = registrations_->Find(friend_.id)->expires_at_ms;
  EXPECT_EQ(Rows(Members()).count(friend_.id), 0u) << "past its end";
}

// OWNER_STATUS.md § `owner-members`: at most 100 rows to a page, in account order; `next_after` while more follow.
TEST_F(RelayRegistrationsTest, TheOwnerReadsMembersAHundredAtATime) {
  for (size_t i = 0; i < relay::kOwnerMembersPage + 5; ++i) {
    relay::Registration r;
    r.account_id = "account:m" + std::to_string(1000 + i);
    r.registration_id = "reg-" + std::to_string(i);
    r.public_key = "p";
    r.kem_public_key = "k";
    r.registered_at_ms = now_;
    r.expires_at_ms = now_ + kDay;
    ASSERT_TRUE(store_->PutRegistration(r));
  }
  const Object first = Members();
  const auto* rows = first.getArray("members");
  ASSERT_NE(rows, nullptr);
  ASSERT_EQ(rows->elements.size(), relay::kOwnerMembersPage);
  const std::string next = first.getString("next_after").value_or("");
  EXPECT_EQ(next, "account:m" + std::to_string(1000 + relay::kOwnerMembersPage - 1));
  const Object second = Members(next);
  ASSERT_NE(second.getArray("members"), nullptr);
  ASSERT_EQ(second.getArray("members")->elements.size(), 5u);
  EXPECT_FALSE(second.getString("next_after").has_value());
  EXPECT_EQ(RelayOwnerMembersPageFromJson(first)->next_after, next) << "as the app reads it";
  EXPECT_EQ(Rows(second).begin()->first, "account:m" + std::to_string(1000 + relay::kOwnerMembersPage));
}
