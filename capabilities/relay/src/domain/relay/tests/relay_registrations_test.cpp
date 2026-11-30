// Who a node relay admits (pp-specs contracts/relay/NODE_RELAY_RECORDS.md; projects/node-relay NR008): its owner, named
// by its certificate, without an invite; every other account with one the owner signed; the owner's revoke leaves the
// invitee collect-only until a newer invite.

#include "domain/relay/RelayInvite.h"
#include "domain/relay/RelayRegistrations.h"

#include "common/ValueJson.h"
#include "foundation/crypto/CryptoUtil.h"
#include "foundation/crypto/HybridKem.h"
#include "foundation/crypto/MlDsa.h"
#include "foundation/crypto/SignedBytes.h"
#include "foundation/crypto/TypedBlob.h"
#include "lib/net/RegistrationSignPayload.h"
#include "lib/net/RelaySignBytes.h"
#include "lib/net/certificate/RelayCertificate.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <chrono>
#include <filesystem>
#include <string>

#include "common/PbrCompat.h"

using namespace pbr;
namespace fs = std::filesystem;

namespace {

constexpr int64_t kNow = 1796169600000; // 2026-12-02
constexpr int64_t kDay = 24LL * 60 * 60 * 1000;
constexpr char kAudience[] = "QmTheRelaysPeerId";

/** An account: its signing key and KEM key from seeds. */
struct Account {
  MlDsaKeyPair signing;
  std::string public_key; // typed, base64
  std::string kem;        // typed, base64
  std::string id;

  explicit Account(const uint8_t seed) {
    signing = MlDsa::GenerateKeyPairFromSeed(ByteVector(pp::kMlDsa65SeedBytes, seed)).value();
    public_key = Base64Encode(TypedSigningPublicKey(signing.public_key).value());
    const auto kem_pair = HybridKem::GenerateKeyPairFromSeed(ByteVector(64, seed)).value();
    kem = Base64Encode(TypedKemPublicKey(kem_pair.public_key).value());
    id = AccountIdFromMlDsaPublicKey(signing.public_key).value();
  }
  std::string Sign(const ByteVector& bytes) const { return Base64Encode(SignTyped(signing.secret_key, bytes).value()); }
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
    const auto op = MlDsa::GenerateKeyPairFromSeed(ByteVector(pp::kMlDsa65SeedBytes, 0x41)).value();
    relay_id_ = MakeOperatorSet(1, {TypedSigningPublicKey(op.public_key).value()})->Id().ToString();
    Make(owner_.id);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }
  void Make(const std::optional<std::string>& owner, const std::string& relay_id = "-") {
    auto store = relay::RegistrationStore::Open(dir_.string(), [this] { return now_; });
    ASSERT_TRUE(store) << store.error().message;
    registrations_ = std::make_unique<relay::RelayRegistrations>(
        std::shared_ptr<relay::RegistrationStore>(std::move(*store)),
        relay::RelayRegistrations::Options{
            .audience = kAudience, .relay_id = relay_id == "-" ? relay_id_ : relay_id, .owner = owner, .clock = [this] {
              return now_;
            }});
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
  relay::RelayAnswer Register(const Account& account, const std::optional<relay::RelayInvite>& invite = {}) {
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
      body.set("invite", relay::InviteToJson(*invite));
    }
    Envelope(body, now_,
             account.Sign(BuildRegistrationSignBytes(kAudience, challenge, account.public_key, account.kem, now_)));
    return Call("register", body);
  }
  relay::RelayInvite Invite(const Account& invitee, const int64_t issued_at, const int64_t lasts = 90 * kDay) {
    relay::RelayInvite invite;
    invite.relay_id = relay_id_;
    invite.provider = owner_.id;
    invite.invitee_account_id = invitee.id;
    invite.issued_at = issued_at;
    invite.expires_at = issued_at + lasts;
    return relay::SignInvite(invite, owner_.signing.secret_key).value();
  }
  relay::RelayAnswer RevokeInvite(const Account& by, const Account& invitee, const int64_t delete_mail) {
    Object body;
    body.set("account_id", by.id);
    body.set("invitee_account_id", invitee.id);
    body.set("delete_mail", delete_mail);
    Envelope(body, now_,
             by.Sign(BuildRelayCallBytes("pp-browser:relay-invite-revoke", kAudience, {}, [&](SignedBytesWriter& out) {
               out.Utf8(by.id).Utf8(invitee.id).U8(static_cast<uint8_t>(delete_mail)).I64(now_);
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
  registrations_->SetOnInviteRevoked([&](const std::string& invitee, const bool delete_mail) {
    revoked = invitee;
    deleted = delete_mail;
  });
  EXPECT_EQ(RevokeInvite(friend_, owner_, 0).status, 403) << "only the owner revokes";
  const auto answer = RevokeInvite(owner_, friend_, 0);
  ASSERT_EQ(answer.status, 200) << answer.body.getString("error").value_or("");
  EXPECT_EQ(revoked, friend_.id);
  EXPECT_FALSE(deleted) << "collect-only: its waiting mail stays";
  EXPECT_FALSE(registrations_->TakesMail(friend_.id));
  EXPECT_TRUE(registrations_->Find(friend_.id).has_value()) << "it can still collect";

  now_ += 1000;
  EXPECT_EQ(Register(friend_, Invite(friend_, kNow - kDay)).code, "invite_required") << "the revoked invite";
  ASSERT_EQ(Register(friend_, Invite(friend_, now_)).status, 200) << "a newer one admits again";
  EXPECT_TRUE(registrations_->TakesMail(friend_.id));
  EXPECT_EQ(RevokeInvite(owner_, owner_, 1).status, 400) << "the owner's own account needs no invite";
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

TEST(RelayOwnerTest, TheOwnerEntryReadsBack) {
  RelayCertificate certificate;
  certificate.body.ext = relay::OwnerExtArea("account:abc");
  EXPECT_EQ(relay::RelayOwner(certificate), "account:abc");
  EXPECT_FALSE(relay::RelayOwner(RelayCertificate{}).has_value());
}
