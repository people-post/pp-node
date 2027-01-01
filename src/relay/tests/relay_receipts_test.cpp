// The relay as its owner's registrar (pp-specs contracts/relay/PROVIDER_RECEIPT.md; node-services NS016): `register`
// answers a provider receipt signed with the relay's certified signing key, `receipt` renews it, and the owner's
// `invite-revoke` issues the receipt revoke the provider's other services honour. Without ownership both ways it
// answers as before (the contract's transition, option C).

#include "node/relay/RegistrationStore.h"
#include "node/relay/RelayRegistrations.h"

#include "common/ValueJson.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/HybridKem.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/SignedBytes.h"
#include "core/crypto/TypedBlob.h"
#include "core/net/RegistrationSignPayload.h"
#include "core/net/RelaySignBytes.h"
#include "core/net/certificate/NodeRelayRecords.h"
#include "core/net/certificate/ProviderReceipt.h"
#include "core/net/certificate/RelayCertificate.h"
#include "core/net/certificate/RelayOwnership.h"
#include "core/people/AccountCard.h"
#include "core/people/CardKeys.h"
#include "core/people/OwnedRelays.h"

#include "crypto/PeerId.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <chrono>
#include <filesystem>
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

/** A raw ML-DSA signer, as a registrar's (the relay's signing key) or an account's. */
core::ProviderBytesSigner RawSigner(const core::ByteVector& secret) {
  return [secret](const core::ByteVector& bytes) -> Roe<std::string> {
    auto signature = MlDsa::Sign(secret, bytes);
    if (!signature) {
      return signature.error();
    }
    return Base64Encode(*signature);
  };
}

/** An account: its signing key and KEM key from seeds, and its card. */
struct Account {
  core::MlDsaKeyPair signing;
  core::ByteVector kem_raw;
  std::string public_key; // typed, base64
  std::string kem;        // typed, base64
  std::string id;

  explicit Account(const uint8_t seed) {
    signing = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, seed)).value();
    public_key = Base64Encode(TypedSigningPublicKey(signing.public_key).value());
    kem_raw = HybridKem::GenerateKeyPairFromSeed(core::ByteVector(64, seed)).value().public_key;
    kem = Base64Encode(TypedKemPublicKey(kem_raw).value());
    id = AccountIdFromMlDsaPublicKey(signing.public_key).value();
  }
  std::string Sign(const core::ByteVector& bytes) const {
    return Base64Encode(SignTyped(signing.secret_key, bytes).value());
  }
  /** Its card, issued a day ago, its key its one device, with `ext` (`owned_relays`). */
  Object Card(const pp::ExtArea& ext = {}) const {
    const AccountRawSignFn sign = RawSigner(signing.secret_key);
    AccountCard card{
        .keys = MakeKeyCard(id, Base64Encode(signing.public_key), Base64Encode(kem_raw), sign).value(),
        .nickname = "n",
        .devices = {AccountCardDevice{.peer_id = crypto::PeerIdFromMlDsaPublicKey(signing.public_key).value(),
                                      .signing_public_key_b64 = public_key,
                                      .kem_public_key_b64 = kem}},
        .issued_at = kNow - kDay,
        .ext = ext};
    return AccountCardToJson(SignAccountCard(std::move(card), sign).value());
  }
};

/** A key from a seed, typed. */
struct Key {
  core::MlDsaKeyPair pair;
  core::ByteVector typed;
  explicit Key(const uint8_t seed) {
    pair = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, seed)).value();
    typed = TypedSigningPublicKey(pair.public_key).value();
  }
};

void Envelope(Object& body, const int64_t timestamp, const std::string& signature) {
  body.set("sign_version", int64_t{4});
  body.set("audience", kAudience);
  body.set("timestamp", timestamp);
  body.set("signature", signature);
}

class RelayReceiptsTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    RelayCertificateBody body;
    body.version = kRelayCertificateVersion2;
    body.founding = MakeOperatorSet(1, {operator_.typed}).value();
    body.sequence = 1;
    body.issued_at = kNow - kDay;
    body.transport_key = transport_.typed;
    body.signing_key = signing_.typed;
    body.bindings = kRelayBindingAmp;
    body.ext = WithRelayOwner({}, owner_.id).value();
    const core::ByteVector blob =
        SignRelayCertificate(body, {OperatorSigner{.signer_index = 0, .secret_key = operator_.pair.secret_key}})
            .value();
    certificate_ = std::make_shared<const core::RelayCertificate>(
        ReceiveRelayCertificate(blob, RelayId{}, kNow, kRelayCertificateVersion2).certificate.value());
    relay_id_ = certificate_->relay_id;
    Make();
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }
  /** The relay, signing with `sign` (empty: it cannot sign). */
  void Make(const bool can_sign = true) {
    registrations_.reset();
    auto store = relay::RegistrationStore::Open(dir_.string(), [this] { return now_; });
    ASSERT_TRUE(store) << store.error().message;
    registrations_ = std::make_unique<relay::RelayRegistrations>(
        std::shared_ptr<relay::RegistrationStore>(std::move(*store)),
        relay::RelayRegistrations::Options{
            .audience = kAudience,
            .relay_id = relay_id_.ToString(),
            .owner = owner_.id,
            .owner_since_ms = owner_since_,
            .clock = [this] { return now_; },
            .certificate = certificate_,
            .sign = can_sign ? RawSigner(signing_.pair.secret_key) : core::ProviderBytesSigner{}});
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
  /** register_start, then register signed by `account`, with `extra` fields (an invite, a card, a receipt). */
  relay::RelayAnswer Register(const Account& account, const Object& extra = {}) {
    Object start;
    start.set("public_key", account.public_key);
    start.set("kem_public_key_b64", account.kem);
    const auto started = Call("register_start", start);
    EXPECT_EQ(started.status, 200) << started.body.getString("error").value_or("");
    const std::string challenge = started.body.getString("challenge").value_or("");
    Object body = extra;
    body.set("challenge", challenge);
    body.set("public_key", account.public_key);
    body.set("kem_public_key_b64", account.kem);
    Envelope(body, now_,
             account.Sign(BuildRegistrationSignBytes(kAudience, challenge, account.public_key, account.kem, now_)));
    return Call("register", body);
  }
  /** The owner registers with its card, listing this relay in `owned_relays` (or not). */
  relay::RelayAnswer RegisterOwner(const bool lists_relay = true) {
    Object extra;
    extra.set("account_card", owner_.Card(lists_relay ? WithOwnedRelays({}, {relay_id_}).value() : pp::ExtArea{}));
    return Register(owner_, extra);
  }
  Object WithInvite(const Account& invitee, const int64_t issued_at, const int64_t lasts = 90 * kDay) {
    RelayInvite invite{.relay_id = relay_id_,
                       .provider = owner_.id,
                       .invitee_account_id = invitee.id,
                       .issued_at = issued_at,
                       .expires_at = issued_at + lasts};
    Object extra;
    extra.set("invite", RelayInviteToJson(SignRelayInvite(invite, RawSigner(owner_.signing.secret_key)).value()));
    return extra;
  }
  relay::RelayAnswer Renew(const Account& account) {
    Object body;
    body.set("account_id", account.id);
    Envelope(body, now_, account.Sign(BuildRelayReceiptRenewSignBytes(kAudience, account.id, now_)));
    return Call("receipt", body);
  }
  /** The owner's invite-revoke, signed at `signed_at` (the owner's device clock), else at this relay's now. */
  relay::RelayAnswer RevokeInvite(const Account& invitee, const std::optional<int64_t> signed_at = std::nullopt) {
    const int64_t at = signed_at.value_or(now_);
    Object body;
    body.set("account_id", owner_.id);
    body.set("invitee_account_id", invitee.id);
    body.set("delete_mail", int64_t{0});
    Envelope(body, at, owner_.Sign(BuildRelayInviteRevokeSignBytes(kAudience, owner_.id, invitee.id, false, at)));
    return Call("invite-revoke", body);
  }
  /** A receipt for `account` the owner's own key signs (signer `provider`), as its app could. */
  Object ProviderSigned(const Account& account, const int64_t issued_at, std::vector<std::string> services = {},
                        const int64_t lifetime = 7 * kDay) const {
    return ProviderReceiptToJson(IssueProviderReceipt(ProviderReceiptTerms{.provider = owner_.id,
                                                                           .signer = {},
                                                                           .account_id = account.id,
                                                                           .services = std::move(services),
                                                                           .issued_at = issued_at,
                                                                           .lifetime_ms = lifetime,
                                                                           .receipt_id = std::nullopt,
                                                                           .ext = {}},
                                                      RawSigner(owner_.signing.secret_key))
                                     .value());
  }
  Object WithReceipt(const Object& receipt) const {
    Object extra;
    extra.set("receipt", receipt);
    return extra;
  }
  /** The authority a service of the owner holds: the owner's card listing the relay, and the relay's certificate. */
  ProviderAuthority Authority() const {
    const auto card = AccountCardFromJson(owner_.Card(WithOwnedRelays({}, {relay_id_}).value())).value();
    return ProviderAuthorityFromCard(card, {*certificate_}, now_).value();
  }
  /** The receipt in `answer`, as another service of the owner receives it. */
  ProviderReceipt Received(const relay::RelayAnswer& answer) const {
    const Object* json = answer.body.getObject("receipt");
    EXPECT_NE(json, nullptr) << "no receipt in the answer";
    if (json == nullptr) {
      return {};
    }
    ProviderReceipt receipt;
    const ProviderReceiptCheck check = ReceiveProviderReceipt(*json, Authority(), now_, &receipt);
    EXPECT_TRUE(check.accepted()) << check.detail;
    return receipt;
  }

  fs::path dir_ = fs::temp_directory_path() /
                  ("pp-relay-receipts-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  int64_t now_ = kNow;
  int64_t owner_since_ = 0;
  Account owner_{0x01};
  Account friend_{0x02};
  Account stranger_{0x03};
  Key operator_{0x41};
  Key transport_{0x42};
  Key signing_{0x43};
  std::shared_ptr<const core::RelayCertificate> certificate_;
  RelayId relay_id_;
  std::unique_ptr<relay::RelayRegistrations> registrations_;
  relay::RelayCallRouter router_;
};

} // namespace

TEST_F(RelayReceiptsTest, RegisterAnswersTheOwnersAndAnInviteesReceiptSignedByTheRelay) {
  const auto owner = RegisterOwner();
  ASSERT_EQ(owner.status, 200) << owner.body.getString("error").value_or("");
  const ProviderReceipt own = Received(owner);
  EXPECT_EQ(own.provider, owner_.id);
  EXPECT_EQ(own.account_id, owner_.id) << "the owner's devices use the owner's services by it";
  EXPECT_EQ(own.signer.relay, relay_id_) << "the relay's certified signing key, for its provider";
  EXPECT_TRUE(own.services.empty()) << "all";
  EXPECT_EQ(own.issued_at, kNow);
  EXPECT_EQ(own.expires_at, kNow + 7 * kDay);

  now_ += 1000;
  const auto invited = Register(friend_, WithInvite(friend_, kNow));
  ASSERT_EQ(invited.status, 200) << invited.body.getString("error").value_or("");
  const ProviderReceipt theirs = Received(invited);
  EXPECT_EQ(theirs.account_id, friend_.id);
  EXPECT_EQ(theirs.expires_at, now_ + 7 * kDay);
  EXPECT_NE(theirs.receipt_id, own.receipt_id);
}

TEST_F(RelayReceiptsTest, NoReceiptOutlivesTheRegistration) {
  ASSERT_EQ(RegisterOwner().status, 200);
  const auto invited = Register(friend_, WithInvite(friend_, kNow - kDay, 3 * kDay));
  ASSERT_EQ(invited.status, 200) << invited.body.getString("error").value_or("");
  EXPECT_EQ(Received(invited).expires_at, kNow + 2 * kDay) << "the invite's end";
}

// The transition (option C): a relay that cannot sign for its owner registers as before, with no receipt.
TEST_F(RelayReceiptsTest, WithoutOwnershipBothWaysRegistrationAnswersAsBefore) {
  const auto no_card = Register(owner_);
  ASSERT_EQ(no_card.status, 200);
  EXPECT_EQ(no_card.body.getObject("receipt"), nullptr) << "no card: the owner's half is unknown";

  const auto not_listed = RegisterOwner(false);
  ASSERT_EQ(not_listed.status, 200);
  EXPECT_EQ(not_listed.body.getObject("receipt"), nullptr) << "the owner's card does not list the relay";
  const auto renewed = Renew(owner_);
  EXPECT_EQ(renewed.code, "registrar_unavailable") << "temporary: the owner's card may list the relay later";
  EXPECT_EQ(renewed.status, 503);
  EXPECT_EQ(renewed.body.getObject("receipt"), nullptr);

  Make(false);
  const auto unsigned_relay = RegisterOwner();
  ASSERT_EQ(unsigned_relay.status, 200);
  EXPECT_EQ(unsigned_relay.body.getObject("receipt"), nullptr) << "no signing key";
  const auto invited = Register(friend_, WithInvite(friend_, kNow));
  ASSERT_EQ(invited.status, 200) << "invites admit as before";
  EXPECT_EQ(invited.body.getObject("receipt"), nullptr);
  const auto no_key = Renew(friend_);
  EXPECT_EQ(no_key.code, "registrar_unavailable");
  EXPECT_EQ(no_key.status, 503);
}

TEST_F(RelayReceiptsTest, ARenewIsAFreshReceiptForAnAccountStillAdmitted) {
  ASSERT_EQ(RegisterOwner().status, 200);
  const ProviderReceipt first = Received(Register(friend_, WithInvite(friend_, kNow)));

  now_ += 5 * kDay;
  ASSERT_TRUE(ProviderReceiptDueForRenewal(first, now_));
  const auto renewed = Renew(friend_);
  ASSERT_EQ(renewed.status, 200) << renewed.body.getString("error").value_or("");
  const ProviderReceipt fresh = Received(renewed);
  EXPECT_EQ(fresh.issued_at, now_);
  EXPECT_EQ(fresh.expires_at, now_ + 7 * kDay);
  EXPECT_NE(fresh.receipt_id, first.receipt_id) << "a renewal is a new receipt";
  EXPECT_EQ(Renew(owner_).status, 200);

  EXPECT_EQ(Renew(stranger_).code, "not_registered");
  Object unsigned_body;
  unsigned_body.set("account_id", friend_.id);
  Envelope(unsigned_body, now_, stranger_.Sign(BuildRelayReceiptRenewSignBytes(kAudience, friend_.id, now_)));
  EXPECT_EQ(Call("receipt", unsigned_body).status, 401) << "signed by another key";
}

TEST_F(RelayReceiptsTest, TheOwnersRevokeIssuesTheReceiptRevokeAndEndsRenewal) {
  ASSERT_EQ(RegisterOwner().status, 200);
  const ProviderReceipt before = Received(Register(friend_, WithInvite(friend_, kNow)));

  now_ += 1000;
  const auto revoked = RevokeInvite(friend_);
  ASSERT_EQ(revoked.status, 200) << revoked.body.getString("error").value_or("");
  const Object* record = revoked.body.getObject("receipt_revoke");
  ASSERT_NE(record, nullptr) << "for the provider's other services";
  core::ProviderReceiptRevoke revoke;
  const ProviderReceiptCheck read = ReceiveProviderReceiptRevoke(*record, Authority(), now_, &revoke);
  ASSERT_TRUE(read.accepted()) << read.detail;
  EXPECT_EQ(revoke.account_id, friend_.id);
  EXPECT_EQ(revoke.revoked_at, now_);
  EXPECT_EQ(revoke.signer.relay, relay_id_);

  const auto held = registrations_->ReceiptRevokes();
  ASSERT_EQ(held.size(), 1u);
  EXPECT_EQ(held[0], revoke);
  const ReceiptRequester requester{.account_id = friend_.id, .signing_key_b64 = friend_.public_key};
  EXPECT_EQ(CheckReceiptForRequest(before, kReceiptServiceRelay, requester, held, now_).verdict,
            ProviderReceiptVerdict::ReceiptRevoked);

  EXPECT_EQ(Renew(friend_).code, "receipt_revoked");
  Make();
  EXPECT_EQ(registrations_->ReceiptRevokes(), held) << "kept in the store";
  EXPECT_EQ(Renew(friend_).code, "receipt_revoked");

  now_ += 1000;
  const auto again = Register(friend_, WithInvite(friend_, now_));
  ASSERT_EQ(again.status, 200) << "a newer invite admits again";
  const ProviderReceipt after = Received(again);
  EXPECT_EQ(CheckReceiptForRequest(after, kReceiptServiceRelay, requester, held, now_).verdict,
            ProviderReceiptVerdict::Accepted)
      << "issued after the revoke";
  EXPECT_EQ(Renew(friend_).status, 200);
}

// The receipt revoke this relay issues is at its own clock and meets only this relay's times: the admission it ended,
// not one after it. An owner's device off this relay's clock revokes a member, then invites it again after the revoke
// by its own clock: the member is admitted, stands, and renews, though on a device behind the invite's issued_at is
// before the relay's receipt revoke.
TEST_F(RelayReceiptsTest, OnADeviceBehindAnInviteAfterTheRevokeAdmitsAMemberThoughBeforeTheRelaysReceiptRevoke) {
  constexpr int64_t kBehind = -3 * 60 * 1000;
  ASSERT_EQ(RegisterOwner().status, 200);
  ASSERT_EQ(Register(friend_, WithInvite(friend_, kNow - kDay)).status, 200);
  now_ = kNow + 60 * 1000;
  const int64_t device = now_ + kBehind; // the owner's device, behind this relay
  const auto revoked = RevokeInvite(friend_, device);
  ASSERT_EQ(revoked.status, 200) << revoked.body.getString("error").value_or("");
  const Object* record = revoked.body.getObject("receipt_revoke");
  ASSERT_NE(record, nullptr) << "the relay's own";
  EXPECT_EQ(record->getIf<int64_t>("revoked_at").value_or(0), now_) << "at this relay's clock";
  EXPECT_TRUE(registrations_->Revoked(friend_.id));
  EXPECT_EQ(Renew(friend_).code, "receipt_revoked");

  now_ += 1000;
  const auto again = Register(friend_, WithInvite(friend_, device + 1)); // after the revoke, on the device
  ASSERT_EQ(again.status, 200) << again.body.getString("error").value_or("");
  EXPECT_FALSE(registrations_->Revoked(friend_.id)) << "a member again";
  now_ += 1000;
  EXPECT_EQ(Renew(friend_).status, 200) << "its renewal is not refused for the earlier revoke";
  Make();
  EXPECT_FALSE(registrations_->Revoked(friend_.id)) << "nor after a restart";
}

// This relay's own receipt revoke, sent back to it (`receipt-revoke` takes it from any sender): it meets this relay's
// admission time, so the account admitted again after it stays a member; and it leaves the invites' row at the owner's
// stamp, which the invite-revoke that issued it recorded.
TEST_F(RelayReceiptsTest, ItsOwnReceiptRevokeSentBackLeavesAMemberAdmittedAgainAfterIt) {
  constexpr int64_t kBehind = -3 * 60 * 1000;
  ASSERT_EQ(RegisterOwner().status, 200);
  ASSERT_EQ(Register(friend_, WithInvite(friend_, kNow - kDay)).status, 200);
  now_ = kNow + 60 * 1000;
  const int64_t device = now_ + kBehind; // the owner's device, behind this relay
  const auto revoked = RevokeInvite(friend_, device);
  ASSERT_EQ(revoked.status, 200) << revoked.body.getString("error").value_or("");
  const Object* own = revoked.body.getObject("receipt_revoke");
  ASSERT_NE(own, nullptr);
  const Object own_revoke = *own;

  now_ += 1000;
  ASSERT_EQ(Register(friend_, WithInvite(friend_, device + 1)).status, 200);
  now_ += 1000;
  const auto sent_back = Call("receipt-revoke", own_revoke);
  ASSERT_EQ(sent_back.status, 200) << sent_back.body.getString("error").value_or("");
  EXPECT_FALSE(registrations_->Revoked(friend_.id)) << "a member still";
  EXPECT_TRUE(registrations_->TakesMail(friend_.id)) << "not collect-only";
  EXPECT_EQ(Renew(friend_).status, 200);
  auto store = relay::RegistrationStore::Open(dir_.string(), [this] { return now_; });
  ASSERT_TRUE(store) << store.error().message;
  EXPECT_EQ((*store)->RevokedAt(friend_.id).value(), device) << "the invites' row stays at the owner's stamp";
}

TEST_F(RelayReceiptsTest, OnADeviceAheadAnInviteAfterTheRevokeAdmitsAMemberThatRenews) {
  constexpr int64_t kAhead = 3 * 60 * 1000;
  ASSERT_EQ(RegisterOwner().status, 200);
  ASSERT_EQ(Register(friend_, WithInvite(friend_, kNow - kDay)).status, 200);
  now_ = kNow + 60 * 1000;
  const int64_t device = now_ + kAhead; // the owner's device, ahead of this relay
  ASSERT_EQ(RevokeInvite(friend_, device).status, 200);
  EXPECT_TRUE(registrations_->Revoked(friend_.id));
  EXPECT_EQ(Register(friend_, WithInvite(friend_, device)).code, "invite_required") << "signed at the revoke";

  now_ += 1000;
  const auto again = Register(friend_, WithInvite(friend_, device + 1));
  ASSERT_EQ(again.status, 200) << again.body.getString("error").value_or("");
  EXPECT_FALSE(registrations_->Revoked(friend_.id));
  now_ += 1000;
  EXPECT_EQ(Renew(friend_).status, 200);
  Make();
  EXPECT_FALSE(registrations_->Revoked(friend_.id));
}

TEST_F(RelayReceiptsTest, ARelayThatCannotSignRevokesInvitesAsBefore) {
  Make(false);
  ASSERT_EQ(RegisterOwner().status, 200);
  ASSERT_EQ(Register(friend_, WithInvite(friend_, kNow)).status, 200);
  const auto revoked = RevokeInvite(friend_);
  ASSERT_EQ(revoked.status, 200);
  EXPECT_EQ(revoked.body.getObject("receipt_revoke"), nullptr);
  EXPECT_FALSE(registrations_->TakesMail(friend_.id));
  EXPECT_TRUE(registrations_->ReceiptRevokes().empty());
}

// PROVIDER_RECEIPT.md § Calls: the relay protocol takes `receipt` in register in place of `invite` when the provider
// already admits the account; the receipt's end caps the registration.
TEST_F(RelayReceiptsTest, AReceiptAdmitsInPlaceOfAnInvite) {
  ASSERT_EQ(RegisterOwner().status, 200);
  const auto by_owner = Register(friend_, WithReceipt(ProviderSigned(friend_, kNow - kDay)));
  ASSERT_EQ(by_owner.status, 200) << by_owner.body.getString("error").value_or("");
  EXPECT_EQ(registrations_->Find(friend_.id)->expires_at_ms, kNow + 6 * kDay) << "no longer than its receipt";
  EXPECT_TRUE(registrations_->TakesMail(friend_.id));
  const ProviderReceipt fresh = Received(by_owner);
  EXPECT_EQ(fresh.expires_at, kNow + 6 * kDay) << "the registrar renews within the registration";

  ASSERT_NE(by_owner.body.getObject("receipt"), nullptr);
  const Object relay_signed = *by_owner.body.getObject("receipt");
  now_ += kDay;
  EXPECT_EQ(Register(friend_).status, 200) << "a member registers again without one (NR008)";
  owner_since_ = now_; // a newcomer again: its receipt is read
  Make();
  const auto by_relay = Register(friend_, WithReceipt(relay_signed));
  ASSERT_EQ(by_relay.status, 200) << "the relay's own receipt: " << by_relay.body.getString("error").value_or("");
  EXPECT_EQ(registrations_->Find(friend_.id)->expires_at_ms, kNow + 6 * kDay);
}

TEST_F(RelayReceiptsTest, AReceiptThatDoesNotHoldIsRefusedWithTheContractsCodes) {
  EXPECT_EQ(Register(friend_, WithReceipt(ProviderSigned(friend_, kNow))).code, "invalid_receipt")
      << "the owner is not registered here: its key is unknown";
  ASSERT_EQ(RegisterOwner().status, 200);
  EXPECT_EQ(Register(friend_, WithReceipt(ProviderSigned(stranger_, kNow))).code, "invalid_receipt")
      << "another account's";
  EXPECT_EQ(Register(friend_, WithReceipt(ProviderSigned(friend_, kNow - 7 * kDay))).code, "receipt_expired");
  EXPECT_EQ(Register(friend_, WithReceipt(ProviderSigned(friend_, kNow + 6 * 60 * 1000))).code, "invalid_receipt")
      << "issued more than 5 minutes ahead";
  EXPECT_EQ(Register(friend_, WithReceipt(ProviderSigned(friend_, kNow, {"llm"}))).code, "receipt_required")
      << "not for the relay";
  Object newer = ProviderSigned(friend_, kNow);
  newer.set("receipt_version", int64_t{2});
  EXPECT_EQ(Register(friend_, WithReceipt(newer)).code, "relay_upgrade_required");
  Object older = ProviderSigned(friend_, kNow);
  older.erase("receipt_version");
  EXPECT_EQ(Register(friend_, WithReceipt(older)).code, "client_upgrade_required");
  Object forged = ProviderSigned(friend_, kNow);
  forged.set("signature", ProviderSigned(stranger_, kNow).getString("signature").value_or(""));
  EXPECT_EQ(Register(friend_, WithReceipt(forged)).code, "invalid_receipt");
  EXPECT_EQ(Register(friend_, WithReceipt(ProviderSigned(friend_, kNow, {"llm", "relay"}))).status, 200);

  EXPECT_EQ(Register(stranger_).code, "invite_required") << "neither: as before";
}

// § Revoke: a service takes a revoke from any sender; this relay ends the account as the owner's invite-revoke does.
TEST_F(RelayReceiptsTest, AReceiptRevokeFromAnySenderEndsTheAccountHere) {
  ASSERT_EQ(RegisterOwner().status, 200);
  const Object before = ProviderSigned(friend_, kNow);
  ASSERT_EQ(Register(friend_, WithReceipt(before)).status, 200);
  const Object invite = WithInvite(friend_, kNow);

  now_ += 1000;
  const core::ProviderReceiptRevoke revoke =
      IssueProviderReceiptRevoke(owner_.id, {}, friend_.id, now_, RawSigner(owner_.signing.secret_key)).value();
  const auto answer = Call("receipt-revoke", ProviderReceiptRevokeToJson(revoke));
  ASSERT_EQ(answer.status, 200) << answer.body.getString("error").value_or("");
  EXPECT_FALSE(registrations_->TakesMail(friend_.id)) << "collect-only";
  EXPECT_TRUE(registrations_->Find(friend_.id).has_value()) << "its waiting mail stays fetchable";
  ASSERT_EQ(registrations_->ReceiptRevokes().size(), 1u);
  EXPECT_EQ(Call("receipt-revoke", ProviderReceiptRevokeToJson(revoke)).status, 200) << "twice changes nothing";

  now_ += 1000;
  EXPECT_EQ(Register(friend_, WithReceipt(before)).code, "receipt_revoked");
  EXPECT_EQ(Register(friend_, invite).code, "invite_required") << "an invite issued before it no longer admits";
  EXPECT_EQ(Renew(friend_).code, "receipt_revoked");
  ASSERT_EQ(Register(friend_, WithReceipt(ProviderSigned(friend_, now_))).status, 200) << "admitted again";
  EXPECT_TRUE(registrations_->TakesMail(friend_.id));
}

TEST_F(RelayReceiptsTest, AReceiptRevokeThatDoesNotHoldIsRefused) {
  ASSERT_EQ(RegisterOwner().status, 200);
  const auto own = IssueProviderReceiptRevoke(owner_.id, {}, owner_.id, now_, RawSigner(owner_.signing.secret_key));
  EXPECT_FALSE(own) << "core refuses to issue it";
  core::ProviderReceiptRevoke of_owner{
      .provider = owner_.id, .signer = {}, .account_id = owner_.id, .revoked_at = now_};
  of_owner = SignProviderReceiptRevoke(of_owner, RawSigner(owner_.signing.secret_key)).value();
  EXPECT_EQ(Call("receipt-revoke", ProviderReceiptRevokeToJson(of_owner)).code, "invalid_revoke")
      << "the provider's own account";
  const auto by_stranger =
      IssueProviderReceiptRevoke(owner_.id, {}, friend_.id, now_, RawSigner(stranger_.signing.secret_key)).value();
  EXPECT_EQ(Call("receipt-revoke", ProviderReceiptRevokeToJson(by_stranger)).code, "invalid_revoke")
      << "not the owner's key";
  const auto ahead =
      IssueProviderReceiptRevoke(owner_.id, {}, friend_.id, now_ + 6 * 60 * 1000, RawSigner(owner_.signing.secret_key))
          .value();
  EXPECT_EQ(Call("receipt-revoke", ProviderReceiptRevokeToJson(ahead)).code, "invalid_revoke") << "too far ahead";
  EXPECT_EQ(Call("receipt-revoke", Object{}).code, "client_upgrade_required") << "no revoke_version";
  EXPECT_TRUE(registrations_->ReceiptRevokes().empty());
}

// A revoke's time only moves forward here, so the furthest it can reach is bounded: a receipt revoke at most 5
// minutes ahead of this relay's clock. One at that bound refuses invites up to it and no later; one past it is refused
// and moves nothing.
TEST_F(RelayReceiptsTest, AReceiptRevokeReachesNoFurtherThanFiveMinutesAhead) {
  constexpr int64_t kBound = 5 * 60 * 1000;
  ASSERT_EQ(RegisterOwner().status, 200);
  const auto past =
      IssueProviderReceiptRevoke(owner_.id, {}, stranger_.id, now_ + kBound + 1, RawSigner(owner_.signing.secret_key))
          .value();
  EXPECT_EQ(Call("receipt-revoke", ProviderReceiptRevokeToJson(past)).code, "invalid_revoke") << "past the bound";
  ASSERT_EQ(Register(stranger_, WithInvite(stranger_, now_)).status, 200) << "it moved nothing";

  const auto at_bound =
      IssueProviderReceiptRevoke(owner_.id, {}, friend_.id, now_ + kBound, RawSigner(owner_.signing.secret_key))
          .value();
  ASSERT_EQ(Call("receipt-revoke", ProviderReceiptRevokeToJson(at_bound)).status, 200) << "at the bound";
  now_ += 1000;
  EXPECT_EQ(Register(friend_, WithInvite(friend_, kNow + kBound)).code, "invite_required") << "up to it";
  ASSERT_EQ(Register(friend_, WithInvite(friend_, kNow + kBound + 1)).status, 200) << "and no later";
}

// The owner's invite-revoke here also refuses a receipt issued before it, whoever signed it.
TEST_F(RelayReceiptsTest, AnInviteRevokeHereRefusesAnEarlierReceipt) {
  Make(false);
  ASSERT_EQ(RegisterOwner().status, 200);
  const Object before = ProviderSigned(friend_, kNow);
  ASSERT_EQ(Register(friend_, WithReceipt(before)).status, 200);
  now_ += 1000;
  ASSERT_EQ(RevokeInvite(friend_).status, 200);
  EXPECT_TRUE(registrations_->ReceiptRevokes().empty()) << "this relay cannot sign one";
  EXPECT_EQ(Register(friend_, WithReceipt(before)).code, "receipt_revoked");
}

// Hongwei, 2026-12-01: renewing a receipt also keeps the registration it admitted, so the app does not register again
// after each renewal; a registration a receipt admitted ends when its newest receipt does.
TEST_F(RelayReceiptsTest, RenewingAReceiptKeepsTheRegistrationItAdmitted) {
  ASSERT_EQ(RegisterOwner().status, 200);
  ASSERT_EQ(Register(friend_, WithReceipt(ProviderSigned(friend_, kNow))).status, 200);
  ASSERT_EQ(registrations_->Find(friend_.id)->expires_at_ms, kNow + 7 * kDay);

  now_ = kNow + 5 * kDay;
  const auto renewed = Renew(friend_);
  ASSERT_EQ(renewed.status, 200) << renewed.body.getString("error").value_or("");
  EXPECT_EQ(Received(renewed).expires_at, now_ + 7 * kDay) << "a full receipt, not cut at the old one's end";

  now_ = kNow + 7 * kDay + 1;
  ASSERT_TRUE(registrations_->Find(friend_.id).has_value()) << "still registered past the old receipt";
  EXPECT_TRUE(registrations_->TakesMail(friend_.id));
  EXPECT_TRUE(std::holds_alternative<std::string>(registrations_->Keys()(friend_.id, Object{})));

  now_ = kNow + 12 * kDay;
  EXPECT_FALSE(registrations_->Find(friend_.id).has_value()) << "not renewed again: it ends with the renewed receipt";
  EXPECT_EQ(Renew(friend_).code, "registration_expired");
}

// A receipt renewal for an account admitted under the owner before (NR008): refused, as after a revoke.
TEST_F(RelayReceiptsTest, ARenewalForAnotherOwnersMemberIsRefused) {
  ASSERT_EQ(RegisterOwner().status, 200);
  ASSERT_EQ(Register(friend_, WithInvite(friend_, kNow)).status, 200);
  now_ = kNow + kDay;
  owner_since_ = now_;
  Make();
  EXPECT_EQ(Renew(friend_).code, "receipt_revoked");
  EXPECT_EQ(Renew(owner_).status, 200) << "the owner renews";
}

// The relay holds membership (NR008): an invite's end bounds the admission, not the renewals after it.
TEST_F(RelayReceiptsTest, AMemberRenewsPastTheInviteThatAdmittedIt) {
  ASSERT_EQ(RegisterOwner().status, 200);
  ASSERT_EQ(Register(friend_, WithInvite(friend_, kNow, 10 * kDay)).status, 200);
  now_ = kNow + 6 * kDay;
  const auto renewed = Renew(friend_);
  ASSERT_EQ(renewed.status, 200) << renewed.body.getString("error").value_or("");
  EXPECT_EQ(Received(renewed).expires_at, now_ + 7 * kDay);
  EXPECT_EQ(registrations_->Find(friend_.id)->expires_at_ms, now_ + 7 * kDay);
}

// The devices the DHT knows when it walks for them: those on the cards of the owner and the members that hold; a
// revoked member's and a registration without a card add none. A call that changes them makes the set read out of date,
// and so does the end of a registration in it.
TEST_F(RelayReceiptsTest, TheHeldDevicesAreTheOwnersAndTheMembersOnTheirCards) {
  const auto device_of = [](const Account& account) {
    return crypto::PeerIdFromMlDsaPublicKey(account.signing.public_key).value();
  };
  auto none = registrations_->HeldDevices();
  ASSERT_TRUE(none) << none.error().message;
  EXPECT_TRUE(none->peer_ids.empty()) << "nobody registered";
  EXPECT_FALSE(registrations_->Stale(*none));
  ASSERT_EQ(RegisterOwner().status, 200);
  EXPECT_TRUE(registrations_->Stale(*none)) << "a registration since";
  Object friend_extra = WithInvite(friend_, kNow, 30 * kDay);
  friend_extra.set("account_card", friend_.Card());
  ASSERT_EQ(Register(friend_, friend_extra).status, 200);
  ASSERT_EQ(Register(stranger_, WithInvite(stranger_, kNow)).status, 200) << "no card";

  std::vector<std::string> expected{device_of(owner_), device_of(friend_)};
  std::sort(expected.begin(), expected.end());
  auto held = registrations_->HeldDevices();
  ASSERT_TRUE(held);
  EXPECT_EQ(held->peer_ids, expected);
  EXPECT_FALSE(registrations_->Stale(*held));
  EXPECT_EQ(held->until_ms, registrations_->Find(friend_.id)->expires_at_ms) << "the earliest end read in";
  now_ = held->until_ms;
  EXPECT_TRUE(registrations_->Stale(*held)) << "the friend's registration ended";
  now_ = kNow;

  ASSERT_EQ(RevokeInvite(friend_).status, 200);
  EXPECT_TRUE(registrations_->Stale(*held));
  EXPECT_EQ(registrations_->HeldDevices()->peer_ids, std::vector<std::string>{device_of(owner_)}) << "revoked";
}

// A card holds at most kMaxAccountCardDevices devices (checked at registration); no more of one are taken whatever the
// store holds, so one member counts for at most that many askers.
TEST_F(RelayReceiptsTest, NoMoreThanACardsMostDevicesAreTakenFromOne) {
  ASSERT_EQ(RegisterOwner().status, 200);
  auto store = relay::RegistrationStore::Open(dir_.string(), [this] { return now_; });
  ASSERT_TRUE(store) << store.error().message;
  relay::Registration many = registrations_->Find(owner_.id).value();
  auto devices = std::make_shared<Array>();
  for (int i = 0; i < 9; ++i) {
    auto device = std::make_shared<Object>();
    device->set("peer_id", "QmDevice" + std::to_string(i));
    devices->elements.emplace_back(device);
  }
  Object card;
  card.set("devices", devices);
  many.account_card = DumpJson(card);
  ASSERT_TRUE((*store)->PutRegistration(many));
  EXPECT_EQ(registrations_->HeldDevices()->peer_ids.size(), core::kMaxAccountCardDevices);
}
