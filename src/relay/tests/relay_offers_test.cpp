// The owner's offer on a node relay (pp-specs NODE_RELAY_RECORDS.md § Offer, § Giving a relay its offer, § What the
// relay says of itself, § The end notice; projects/relay-payment): `offers` serves what the relay holds, the networks
// it reads and the limits it enforces; `offer-set` takes a newer one the owner signed, checked with the owner's key as
// the node holds it (RP002), and refuses an earlier one, so nobody can put an older price back, one promising more
// than the relay enforces (RP010), and a price whose `pay_to` the ledger doesn't confirm (RP011); `end-set` takes the
// provider's end notice, at least a grace period ahead.

#include "node/relay/RelayOffers.h"

#include "relay/RelayOperator.h"

#include "common/ValueJson.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/SignedBytes.h"
#include "core/crypto/TypedBlob.h"
#include "core/net/RelayPayment.h"
#include "core/net/certificate/NodeRelayRecords.h"
#include "core/net/certificate/RelayCertificate.h"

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
constexpr int64_t kMinute = 60 * 1000;
constexpr uint64_t kGraceS = 30 * 24 * 3600;
constexpr int64_t kGraceMs = static_cast<int64_t>(kGraceS) * 1000;
const std::string kNetwork = "pp-test-net";

/** An account: its signing key from a seed. */
struct Account {
  core::MlDsaKeyPair signing;
  std::string public_key; // typed, base64
  std::string id;

  explicit Account(const uint8_t seed) {
    signing = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, seed)).value();
    public_key = Base64Encode(TypedSigningPublicKey(signing.public_key).value());
    id = AccountIdFromMlDsaPublicKey(signing.public_key).value();
  }
};

class RelayOffersTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    const auto op = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, 0x41)).value();
    relay_id_ = MakeOperatorSet(1, {TypedSigningPublicKey(op.public_key).value()})->Id();
    Open();
  }
  void TearDown() override {
    offers_.reset();
    store_.reset();
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  /** The relay's offers over the store in `dir_` (again: as after a restart). */
  void Open() {
    offers_.reset();
    store_.reset();
    store_ = std::shared_ptr<relay::PaymentStore>(std::move(relay::PaymentStore::Open(dir_.string()).value()));
    offers_ = std::make_unique<relay::RelayOffers>(
        store_, relay::RelayOffers::Options{.relay_id = relay_id_,
                                            .owner = owner_id_,
                                            .owner_key = [this]() { return owner_key_; },
                                            .known_networks = [this]() { return known_networks_; },
                                            .check_pay_to =
                                                [this](const relay::PaymentTarget& target) {
                                                  read_pay_to_.push_back(target);
                                                  return pay_to_;
                                                },
                                            .limits = limits_,
                                            .clock = [this]() { return now_; }});
    router_ = relay::RelayCallRouter{};
    offers_->AddCalls(router_);
  }

  /** An offer to friends from `by` on `relay`, signed by `signer` (the owner on this relay by default). */
  Object OfferJson(const int64_t issued_at, const uint64_t price = 0, const Account* signer = nullptr,
                   const Account* by = nullptr, std::optional<RelayId> relay = std::nullopt,
                   const RelayOfferWho who = RelayOfferWho::Friends, const uint32_t retention_days = 7,
                   const std::string& network = kNetwork) const {
    RelayOffer offer;
    offer.provider = (by ? *by : owner_).id;
    offer.relay_id = relay.value_or(relay_id_);
    offer.who = who;
    offer.retention_days = retention_days;
    offer.max_records = 1000;
    offer.max_bytes = 16777216;
    offer.price_minor = price;
    offer.issued_at = issued_at;
    if (price > 0) {
      offer.ext = WithRelayPayTo(offer.ext, RelayPayTo{.network_id = network, .account = 4242}).value();
    }
    const core::ByteVector secret = (signer ? *signer : owner_).signing.secret_key;
    auto signed_offer = SignRelayOffer(offer, [secret](const core::ByteVector& bytes) -> Roe<std::string> {
      return Base64Encode(SignTyped(secret, bytes).value());
    });
    return RelayOfferToJson(signed_offer.value());
  }

  relay::RelayAnswer Call(const std::string& op, const Object& body) {
    Object frame;
    frame.set("op", op);
    frame.set("body", std::make_shared<Object>(body));
    const std::string text = DumpJson(frame);
    return router_.Route("QmSomePeer", std::vector<uint8_t>(text.begin(), text.end()));
  }
  relay::RelayAnswer Set(const Object& offer) { return Call("offer-set", offer); }
  relay::RelayAnswer SetEnd(const Object& notice) { return Call("end-set", notice); }

  /** The owner's end notice for this relay. */
  Object EndJson(const int64_t issued_at, const int64_t ends_at, const Account* by = nullptr) const {
    const Account& provider = by ? *by : owner_;
    RelayEndNotice notice;
    notice.provider = provider.id;
    notice.relay_id = relay_id_;
    notice.issued_at = issued_at;
    notice.ends_at = ends_at;
    const core::ByteVector secret = provider.signing.secret_key;
    auto signed_notice = SignRelayEndNotice(notice, [secret](const core::ByteVector& bytes) -> Roe<std::string> {
      return Base64Encode(SignTyped(secret, bytes).value());
    });
    return RelayEndNoticeToJson(signed_notice.value());
  }

  /** `offers`' whole answer, read as an app reads it. */
  RelayOffersAnswer Answer() {
    const auto answer = Call("offers", Object{});
    EXPECT_EQ(answer.status, 200);
    return ReadRelayOffersAnswer(answer.body, relay_id_, owner_.id, owner_.public_key).value();
  }

  /** The offers `offers` answers. */
  std::vector<Object> Served() {
    const auto answer = Call("offers", Object{});
    EXPECT_EQ(answer.status, 200);
    EXPECT_EQ(answer.body.getNonNegInt("schema_version").value_or(0), 1u);
    std::vector<Object> out;
    if (const auto list = answer.body.getArray("offers")) {
      for (const auto& item : list->elements) {
        if (const auto* object = std::get_if<ObjectPtr>(&item)) {
          out.push_back(**object);
        }
      }
    }
    return out;
  }

  const Account owner_{0x01};
  const Account stranger_{0x02};
  std::optional<std::string> owner_id_ = owner_.id;
  RelayId relay_id_;
  std::optional<std::string> owner_key_ = owner_.public_key;
  std::vector<std::string> known_networks_ = {kNetwork};
  std::shared_ptr<relay::RelayLimitsNow> limits_ = std::make_shared<relay::RelayLimitsNow>(kGraceS);
  relay::PaymentWatcher::Availability pay_to_;
  std::vector<relay::PaymentTarget> read_pay_to_;
  int64_t now_ = kNow;
  fs::path dir_ = fs::temp_directory_path() /
                  ("pp-relay-offers-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::shared_ptr<relay::PaymentStore> store_;
  std::unique_ptr<relay::RelayOffers> offers_;
  relay::RelayCallRouter router_;
};

TEST_F(RelayOffersTest, AFreeRelayServesNoOffer) {
  EXPECT_TRUE(Served().empty());
  EXPECT_FALSE(offers_->InForce(RelayOfferWho::Friends));
}

TEST_F(RelayOffersTest, TheOwnersOfferIsTakenServedAndKeptAcrossARestart) {
  const Object offer = OfferJson(kNow - kMinute);
  const auto taken = Set(offer);
  EXPECT_EQ(taken.status, 200) << taken.code;
  EXPECT_TRUE(taken.body.empty());
  ASSERT_EQ(Served().size(), 1u);
  EXPECT_EQ(Served()[0], offer);

  Open();
  ASSERT_EQ(Served().size(), 1u);
  EXPECT_EQ(Served()[0], offer);
  const auto in_force = offers_->InForce(RelayOfferWho::Friends);
  ASSERT_TRUE(in_force);
  EXPECT_EQ(in_force->issued_at, kNow - kMinute);
}

TEST_F(RelayOffersTest, TheHeldOfferSentAgainIsTakenAnEarlierOneIsRefused) {
  const Object held = OfferJson(kNow);
  ASSERT_EQ(Set(held).status, 200);
  EXPECT_EQ(Set(held).status, 200);
  // The same terms signed again are another record (an ML-DSA signature is randomised), not newer: refused. An app
  // that retries sends the JSON it sent.
  EXPECT_EQ(Set(OfferJson(kNow)).code, "invalid_request");
  ASSERT_EQ(Served().size(), 1u);
  EXPECT_EQ(Served()[0], held);

  const auto older = Set(OfferJson(kNow - kMinute));
  EXPECT_EQ(older.status, 400);
  EXPECT_EQ(older.code, "invalid_request");
  // Another offer at the same time is refused too: the relay keeps the one it took first.
  const auto same_time = Set(OfferJson(kNow, 0, nullptr, nullptr, std::nullopt, RelayOfferWho::Friends, 30));
  EXPECT_EQ(same_time.code, "invalid_request");

  ASSERT_EQ(Set(OfferJson(kNow + kMinute)).status, 200);
  EXPECT_EQ(offers_->InForce(RelayOfferWho::Friends)->issued_at, kNow + kMinute);
  EXPECT_EQ(Served().size(), 1u);
}

TEST_F(RelayOffersTest, OnlyTheOwnersOfferForThisRelayIsTaken) {
  // Another provider, signing with its own key: only the owner sets it (OWNER_STATUS.md § Refusals).
  const auto stranger = Set(OfferJson(kNow, 0, &stranger_, &stranger_));
  EXPECT_EQ(stranger.code, "owner_only");
  EXPECT_EQ(stranger.status, 403);
  // The owner as provider, signed by another key.
  EXPECT_EQ(Set(OfferJson(kNow, 0, &stranger_)).code, "invalid_request");
  // The owner's offer for another relay.
  const auto other = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, 0x42)).value();
  const RelayId other_relay = MakeOperatorSet(1, {TypedSigningPublicKey(other.public_key).value()})->Id();
  EXPECT_EQ(Set(OfferJson(kNow, 0, nullptr, nullptr, other_relay)).code, "invalid_request");
  EXPECT_TRUE(Served().empty());
}

TEST_F(RelayOffersTest, ARelayNamingNoOwnerTakesNoOfferOrEndNotice) {
  owner_id_.reset();
  Open();
  EXPECT_EQ(Set(OfferJson(kNow)).code, "owner_only");
  EXPECT_EQ(SetEnd(EndJson(kNow, kNow + kGraceMs)).code, "owner_only");
  EXPECT_TRUE(Served().empty());
}

TEST_F(RelayOffersTest, AnotherProvidersEndNoticeIsOwnerOnly) {
  EXPECT_EQ(SetEnd(EndJson(kNow, kNow + kGraceMs, &stranger_)).code, "owner_only");
}

TEST_F(RelayOffersTest, IssuedAtMayBeAtMostFiveMinutesAhead) {
  EXPECT_EQ(Set(OfferJson(kNow + 5 * kMinute + 1)).code, "invalid_request");
  EXPECT_EQ(Set(OfferJson(kNow + 5 * kMinute)).status, 200);
}

TEST_F(RelayOffersTest, APricedOfferIsTakenOnANetworkTheRelayCanRead) {
  const Object priced = OfferJson(kNow, 500);
  EXPECT_EQ(Set(priced).status, 200);
  const auto in_force = offers_->InForce(RelayOfferWho::Friends);
  ASSERT_TRUE(in_force);
  EXPECT_EQ(in_force->price_minor, 500u);
  EXPECT_EQ(RelayOfferPayTo(*in_force)->network_id, kNetwork);
  ASSERT_EQ(read_pay_to_.size(), 1u) << "its pay_to read on the ledger, once";
  EXPECT_EQ(read_pay_to_[0], (relay::PaymentTarget{.network = kNetwork, .pay_to = 4242}));

  // Free again: a newer offer at price 0.
  EXPECT_EQ(Set(OfferJson(kNow + kMinute)).status, 200);
  EXPECT_EQ(offers_->InForce(RelayOfferWho::Friends)->price_minor, 0u);
}

TEST_F(RelayOffersTest, APricedOfferOnANetworkTheRelayCantReadIsPaymentUnavailable) {
  known_networks_.clear();
  const auto refused = Set(OfferJson(kNow, 500));
  EXPECT_EQ(refused.code, "payment_unavailable");
  EXPECT_EQ(refused.body.getString("reason").value_or(""), "no_network");
  EXPECT_TRUE(Served().empty());
  EXPECT_TRUE(read_pay_to_.empty()) << "the ledger is read last";
  EXPECT_EQ(Set(OfferJson(kNow)).status, 200) << "a free offer needs no network";

  // The contract's order: an older priced offer reads invalid_request before its network is looked at.
  EXPECT_EQ(Set(OfferJson(kNow - kMinute, 500)).code, "invalid_request");
}

TEST_F(RelayOffersTest, OffersToAnyoneAreNotTaken) {
  EXPECT_EQ(Set(OfferJson(kNow, 0, nullptr, nullptr, std::nullopt, RelayOfferWho::Anyone)).code, "invalid_request");
  EXPECT_TRUE(Served().empty());
}

TEST_F(RelayOffersTest, WithoutTheOwnersKeyNoOfferIsTaken) {
  owner_key_.reset();
  const auto refused = Set(OfferJson(kNow));
  EXPECT_EQ(refused.code, "invalid_request");
  EXPECT_TRUE(Served().empty());
}

// RP002: the claim keeps the claiming account's key beside the certificate; it serves only while that account owns.
TEST_F(RelayOffersTest, TheKeptOwnerKeyIsTheClaimingAccountsOnly) {
  const std::string relay_dir = (dir_ / "relay").string();
  EXPECT_FALSE(relay::KeptRelayOwnerKey(relay_dir, owner_.id));
  ASSERT_TRUE(relay::KeepRelayOwnerKey(relay_dir, owner_.id, owner_.public_key));
  EXPECT_EQ(relay::KeptRelayOwnerKey(relay_dir, owner_.id), owner_.public_key);
  EXPECT_FALSE(relay::KeptRelayOwnerKey(relay_dir, stranger_.id));
#if !defined(_WIN32) // POSIX modes: Windows' std::filesystem only emulates them (read-only or not)
  EXPECT_EQ(fs::status(fs::path(relay_dir) / relay::kRelayOwnerKeyFileName).permissions() & fs::perms::all,
            fs::perms::owner_read | fs::perms::owner_write);
#endif
}

// RP011: a price is taken only once the ledger says its pay_to account exists; no answer is a refusal too.
TEST_F(RelayOffersTest, APricedOfferWaitsForTheLedgerToConfirmItsPayTo) {
  pay_to_ = {.available = false, .reason = "no such account", .code = RelayPaymentUnavailableReason::kNoAccount};
  auto refused = Set(OfferJson(kNow, 500));
  EXPECT_EQ(refused.status, 503);
  EXPECT_EQ(refused.code, "payment_unavailable");
  EXPECT_EQ(refused.body.getString("reason").value_or(""), "no_account");
  pay_to_ = {.available = false, .reason = "no node", .code = RelayPaymentUnavailableReason::kLedgerUnreachable};
  refused = Set(OfferJson(kNow, 500));
  EXPECT_EQ(refused.body.getString("reason").value_or(""), "ledger_unreachable");
  EXPECT_TRUE(Served().empty());

  pay_to_ = {};
  EXPECT_EQ(Set(OfferJson(kNow, 500)).status, 200) << "the owner's app tries again";
  EXPECT_EQ(offers_->InForce(RelayOfferWho::Friends)->price_minor, 500u);
}

// RP009: beside the offers, the networks the relay reads and what it enforces, open to anyone.
TEST_F(RelayOffersTest, TheAnswerSaysWhatTheRelayReadsAndEnforces) {
  RelayOffersAnswer answer = Answer();
  EXPECT_EQ(answer.payment_networks, std::vector<std::string>{kNetwork});
  ASSERT_TRUE(answer.limits);
  EXPECT_EQ(answer.limits->grace_s, kGraceS);
  EXPECT_FALSE(answer.limits->store) << "the store is off";
  EXPECT_FALSE(answer.end);

  const RelayMailboxLimits mailbox{.retention_days = 7, .max_records = 1000, .max_bytes = 16777216};
  const RelayStoreLimits store{.quota_bytes = 256u << 20,
                               .max_blob_bytes = 256u << 20,
                               .max_pending = 4,
                               .pending_s = 86400,
                               .read_bytes_per_day = 4ull << 30,
                               .anyone_by = "owner"};
  limits_->SetMailbox(mailbox);
  limits_->SetStore(store);
  answer = Answer();
  EXPECT_EQ(answer.limits, (RelayLimits{.grace_s = kGraceS, .mailbox = mailbox, .store = store}));
  limits_->SetStore(std::nullopt);
  EXPECT_FALSE(Answer().limits->store);
}

// RP010: an offer may promise less than the relay enforces, never more; the refusal says what the relay enforces.
TEST_F(RelayOffersTest, AnOfferPromisingMoreThanTheRelayEnforcesIsRefusedWithItsLimits) {
  EXPECT_EQ(Set(OfferJson(kNow - 2 * kMinute)).status, 200) << "no mailbox: nothing to check it against";
  limits_->SetMailbox(RelayMailboxLimits{.retention_days = 5, .max_records = 1000, .max_bytes = 16777216});
  const auto refused = Set(OfferJson(kNow - kMinute)); // promises 7 days
  EXPECT_EQ(refused.code, "invalid_request");
  const auto* limits = refused.body.getObject("limits");
  ASSERT_TRUE(limits);
  const auto read = RelayLimitsFromJson(*limits);
  ASSERT_TRUE(read);
  EXPECT_EQ(read->mailbox.retention_days, 5u);
  EXPECT_EQ(read->grace_s, kGraceS);
  EXPECT_EQ(Set(OfferJson(kNow, 0, nullptr, nullptr, std::nullopt, RelayOfferWho::Friends, 3)).status, 200);
}

TEST_F(RelayOffersTest, TheEndNoticeIsTakenServedAndWithdrawn) {
  EXPECT_FALSE(offers_->EndNotice());
  const Object notice = EndJson(kNow, kNow + kGraceMs);
  ASSERT_EQ(SetEnd(notice).status, 200);
  EXPECT_EQ(SetEnd(notice).status, 200) << "the held notice again";
  ASSERT_TRUE(offers_->EndNotice());
  EXPECT_EQ(offers_->EndNotice()->ends_at, kNow + kGraceMs);
  const auto served = Call("offers", Object{});
  ASSERT_TRUE(served.body.getObject("end"));
  EXPECT_EQ(*served.body.getObject("end"), notice) << "served as received";
  EXPECT_EQ(Answer().end->ends_at, kNow + kGraceMs);

  Open();
  EXPECT_EQ(offers_->EndNotice()->ends_at, kNow + kGraceMs) << "kept across a restart";

  // Sooner than a grace period after it is issued, older, or not the owner's: refused, and the held one stands.
  EXPECT_EQ(SetEnd(EndJson(kNow + kMinute, kNow + kMinute + kGraceMs - 1)).code, "invalid_request");
  EXPECT_EQ(SetEnd(EndJson(kNow - kMinute, kNow + 2 * kGraceMs)).code, "invalid_request");
  EXPECT_EQ(offers_->EndNotice()->ends_at, kNow + kGraceMs);

  // A later notice moves the end; ends_at 0 withdraws it.
  ASSERT_EQ(SetEnd(EndJson(kNow + kMinute, kNow + 2 * kGraceMs)).status, 200);
  EXPECT_EQ(offers_->EndNotice()->ends_at, kNow + 2 * kGraceMs);
  ASSERT_EQ(SetEnd(EndJson(kNow + 2 * kMinute, 0)).status, 200);
  EXPECT_FALSE(offers_->EndNotice());
  EXPECT_FALSE(Call("offers", Object{}).body.getObject("end"));
  EXPECT_EQ(SetEnd(EndJson(kNow + kMinute, kNow + 3 * kGraceMs)).code, "invalid_request")
      << "an older notice can't come back after the withdrawal";
}

TEST_F(RelayOffersTest, WithoutTheOwnersKeyNoEndNoticeIsTaken) {
  owner_key_.reset();
  EXPECT_EQ(SetEnd(EndJson(kNow, kNow + kGraceMs)).code, "invalid_request");
  EXPECT_FALSE(offers_->EndNotice());
}

} // namespace
