// Quotes on a priced relay (pp-specs PAYMENT.md § The quote call; projects/relay-payment), end to end in-process: the
// owner prices the relay, an account asks a quote, the fake ledger gets the transfer, the watcher credits it, and the
// status says so. Who may ask, the bounds, and no quote while the ledger can't be read.

#include "node/relay/RelayPayments.h"

#include "FakePaymentLedger.h"

#include "node/relay/RelayOffers.h"
#include "node/relay/RelayRegistrations.h"

#include "common/ValueJson.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/HybridKem.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/SignedBytes.h"
#include "core/crypto/TypedBlob.h"
#include "core/net/RegistrationSignPayload.h"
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
using relay::testing::FakeLedger;
using relay::testing::kNetwork;
using relay::testing::kPayTo;
using relay::testing::Pay;
namespace fs = std::filesystem;

namespace {

constexpr int64_t kNow = 1796169600000; // 2026-12-02
constexpr int64_t kHour = 60LL * 60 * 1000;
constexpr int64_t kDay = 24 * kHour;
constexpr char kAudience[] = "QmTheRelaysPeerId";
constexpr uint64_t kPrice = 300;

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

class RelayPaymentsTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    const auto op = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, 0x41)).value();
    relay_id_ = MakeOperatorSet(1, {TypedSigningPublicKey(op.public_key).value()})->Id();
    auto registrations = relay::RegistrationStore::Open((dir_ / "reg").string(), [this] { return now_; });
    ASSERT_TRUE(registrations);
    registrations_ = std::make_unique<relay::RelayRegistrations>(
        std::shared_ptr<relay::RegistrationStore>(std::move(*registrations)),
        relay::RelayRegistrations::Options{
            .audience = kAudience, .relay_id = relay_id_.ToString(), .owner = owner_.id, .clock = [this] {
              return now_;
            }});
    store_ =
        std::shared_ptr<relay::PaymentStore>(std::move(relay::PaymentStore::Open((dir_ / "pay").string()).value()));
    offers_ = std::make_unique<relay::RelayOffers>(
        store_, relay::RelayOffers::Options{.relay_id = relay_id_,
                                            .owner = owner_.id,
                                            .owner_key = [this]() { return std::optional(owner_.public_key); },
                                            .known_networks = [] { return std::vector<std::string>{kNetwork}; },
                                            .clock = [this] { return now_; }});
    watcher_ = std::make_shared<relay::PaymentWatcher>(
        store_, relay::PaymentWatcher::Options{
                    .ledger = [this](const std::string& network) -> std::shared_ptr<relay::PaymentLedger> {
                      return network == kNetwork ? ledger_ : nullptr;
                    },
                    .clock = [this] { return now_; }});
    payments_ = std::make_unique<relay::RelayPayments>(
        store_, watcher_,
        relay::RelayPayments::Options{
            .audience = kAudience,
            .owner = owner_.id,
            .offer = [this] { return offers_->InForce(RelayOfferWho::Friends); },
            .check_payer = [this](const std::string& account,
                                  const Object& body) { return registrations_->CheckPayer(account, body); },
            .quote_ms = 24 * kHour,
            .clock = [this] { return now_; },
            .random =
                [this] {
                  core::PayReferenceBytes bytes{};
                  bytes.fill(++draws_);
                  return bytes;
                }});
    registrations_->AddCalls(router_);
    offers_->AddCalls(router_);
    payments_->AddCalls(router_);
    registrations_->SetPaidTime(payments_->PaidTime());
    ASSERT_EQ(Register(owner_).status, 200);
  }
  void TearDown() override {
    payments_.reset();
    watcher_.reset();
    offers_.reset();
    store_.reset();
    registrations_.reset();
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  relay::RelayAnswer Call(const std::string& op, const Object& body) {
    Object frame;
    frame.set("op", op);
    frame.set("body", body);
    const std::string text = DumpJson(frame);
    return router_.Route("QmCaller", {text.begin(), text.end()});
  }
  relay::RelayAnswer Register(const Account& account, const std::optional<RelayInvite>& invite = {}) {
    Object start;
    start.set("public_key", account.public_key);
    start.set("kem_public_key_b64", account.kem);
    const std::string challenge = Call("register_start", start).body.getString("challenge").value_or("");
    Object body;
    body.set("challenge", challenge);
    body.set("public_key", account.public_key);
    body.set("kem_public_key_b64", account.kem);
    if (invite) {
      body.set("invite", RelayInviteToJson(*invite));
    }
    Envelope(body, now_,
             account.Sign(BuildRegistrationSignBytes(kAudience, challenge, account.public_key, account.kem, now_)));
    return Call("register", body);
  }
  RelayInvite Invite(const Account& invitee) {
    RelayInvite invite;
    invite.relay_id = relay_id_;
    invite.provider = owner_.id;
    invite.invitee_account_id = invitee.id;
    invite.issued_at = now_;
    invite.expires_at = now_ + 90 * kDay;
    const core::ByteVector secret = owner_.signing.secret_key;
    return SignRelayInvite(invite,
                           [secret](const core::ByteVector& bytes) -> Roe<std::string> {
                             return Base64Encode(SignTyped(secret, bytes).value());
                           })
        .value();
  }
  /** The owner prices the relay: an offer to friends at `price` a month, paid to kPayTo on kNetwork. */
  void Price(const uint64_t price, const int64_t issued_at) {
    RelayOffer offer;
    offer.provider = owner_.id;
    offer.relay_id = relay_id_;
    offer.who = RelayOfferWho::Friends;
    offer.retention_days = 7;
    offer.max_records = 1000;
    offer.max_bytes = 16777216;
    offer.price_minor = price;
    offer.issued_at = issued_at;
    if (price > 0) {
      offer.ext = WithRelayPayTo(offer.ext, RelayPayTo{.network_id = kNetwork, .account = kPayTo}).value();
    }
    const core::ByteVector secret = owner_.signing.secret_key;
    const auto signed_offer = SignRelayOffer(offer, [secret](const core::ByteVector& bytes) -> Roe<std::string> {
      return Base64Encode(SignTyped(secret, bytes).value());
    });
    const auto set = Call("offer-set", RelayOfferToJson(signed_offer.value()));
    ASSERT_EQ(set.status, 200) << set.code;
  }
  relay::RelayAnswer Ask(const Account& account, const uint64_t periods,
                         const std::optional<RelayInvite>& invite = {}) {
    Object body;
    body.set("public_key", account.public_key);
    body.set("periods", static_cast<int64_t>(periods));
    if (invite) {
      body.set("invite", RelayInviteToJson(*invite));
    }
    Envelope(body, now_, account.Sign(BuildRelayPayQuoteSignBytes(kAudience, account.public_key, periods, now_)));
    return Call("pay-quote", body);
  }
  relay::RelayAnswer Renew(const Account& account) {
    Object body;
    body.set("account_id", account.id);
    Envelope(body, now_, account.Sign(BuildRelayReceiptRenewSignBytes(kAudience, account.id, now_)));
    return Call("receipt", body);
  }
  /** Pays `quote` in full on the fake ledger and lets the watcher read it. */
  void PayInFull(const core::RelayPayQuote& quote) {
    ledger_->AddBlock({Pay(quote.reference, quote.amount)});
    ledger_->FinalizeAll();
    watcher_->ReadOnce();
  }
  core::RelayPayQuote Quote(const Account& account, const uint64_t periods) {
    const auto answer = Ask(account, periods);
    EXPECT_EQ(answer.status, 200) << answer.code << " " << answer.body.getString("error").value_or("");
    auto quote = core::RelayPayQuoteFromJson(answer.body);
    EXPECT_TRUE(quote) << DumpJson(answer.body);
    return quote ? *quote : core::RelayPayQuote{};
  }

  const Account owner_{0x01};
  const Account friend_{0x02};
  const Account stranger_{0x03};
  RelayId relay_id_;
  int64_t now_ = kNow;
  uint8_t draws_ = 0;
  fs::path dir_ = fs::temp_directory_path() /
                  ("pp-relay-quotes-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  std::shared_ptr<FakeLedger> ledger_ = std::make_shared<FakeLedger>();
  std::unique_ptr<relay::RelayRegistrations> registrations_;
  std::shared_ptr<relay::PaymentStore> store_;
  std::unique_ptr<relay::RelayOffers> offers_;
  std::shared_ptr<relay::PaymentWatcher> watcher_;
  std::unique_ptr<relay::RelayPayments> payments_;
  relay::RelayCallRouter router_;
};

TEST_F(RelayPaymentsTest, AFreeRelayAndItsOwnerAnswerFree) {
  ASSERT_EQ(Register(friend_, Invite(friend_)).status, 200);
  EXPECT_EQ(Quote(friend_, 1).state, RelayPayState::kFree);
  Price(kPrice, now_);
  EXPECT_EQ(Quote(owner_, 1).state, RelayPayState::kFree);
  EXPECT_EQ(Quote(owner_, 0).state, RelayPayState::kFree);
}

TEST_F(RelayPaymentsTest, AQuoteMatchesTheOfferAndIsGivenAgainUntilItEnds) {
  ASSERT_EQ(Register(friend_, Invite(friend_)).status, 200); // before the price: kept until its next renewal
  Price(kPrice, now_);
  EXPECT_EQ(Quote(friend_, 0).state, RelayPayState::kNone);

  const auto quote = Quote(friend_, 2);
  EXPECT_EQ(quote.state, RelayPayState::kPending);
  EXPECT_EQ(quote.amount, 2 * kPrice);
  EXPECT_EQ(quote.network, kNetwork);
  EXPECT_EQ(quote.pay_to, kPayTo);
  EXPECT_EQ(quote.expires_at, now_ + 24 * kHour);
  EXPECT_TRUE(IsPayReference(quote.reference));
  EXPECT_TRUE(RelayPayQuoteMatchesOffer(quote, *offers_->InForce(RelayOfferWho::Friends)));

  now_ += kHour;
  EXPECT_EQ(Quote(friend_, 2).reference, quote.reference) << "the same periods, pending: the same quote";
  EXPECT_NE(Quote(friend_, 3).reference, quote.reference);
  now_ += 24 * kHour;
  EXPECT_NE(Quote(friend_, 2).reference, quote.reference) << "ended: a new one";
}

TEST_F(RelayPaymentsTest, PayingTheQuoteCreditsItAndTheStatusSaysSo) {
  ASSERT_EQ(Register(friend_, Invite(friend_)).status, 200); // before the price: kept until its next renewal
  Price(kPrice, now_);
  const auto quote = Quote(friend_, 1);
  ledger_->AddBlock({Pay(quote.reference, kPrice)});
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  const auto status = Quote(friend_, 0);
  EXPECT_EQ(status.state, RelayPayState::kCredited);
  EXPECT_EQ(status.received, kPrice);
  EXPECT_EQ(status.paid_until, now_ + relay::kPeriodMs);
  EXPECT_NE(Quote(friend_, 1).reference, quote.reference) << "more time: a new quote";
}

TEST_F(RelayPaymentsTest, ANewOfferMakesANewQuoteAndTheOldOneKeepsItsTerms) {
  ASSERT_EQ(Register(friend_, Invite(friend_)).status, 200); // before the price: kept until its next renewal
  Price(kPrice, now_);
  const auto old_quote = Quote(friend_, 1);
  now_ += kHour;
  Price(2 * kPrice, now_);
  const auto new_quote = Quote(friend_, 1);
  EXPECT_NE(new_quote.reference, old_quote.reference);
  EXPECT_EQ(new_quote.amount, 2 * kPrice);
  ledger_->AddBlock({Pay(old_quote.reference, kPrice)}); // paid at the old price: still credited
  ledger_->FinalizeAll();
  watcher_->ReadOnce();
  EXPECT_EQ(store_->Quote(old_quote.reference).value()->credited_ms, now_);
}

TEST_F(RelayPaymentsTest, OnlyARegisteredAccountOrOneWithAnInviteMayAsk) {
  Price(kPrice, now_);
  EXPECT_EQ(Ask(stranger_, 1).code, "invite_required");
  const auto answer = Ask(stranger_, 1, Invite(stranger_));
  EXPECT_EQ(answer.status, 200) << answer.code;
  EXPECT_EQ(core::RelayPayQuoteFromJson(answer.body)->state, RelayPayState::kPending);
}

TEST_F(RelayPaymentsTest, PeriodsAreZeroToTwelveAndTheCallIsChecked) {
  ASSERT_EQ(Register(friend_, Invite(friend_)).status, 200); // before the price: kept until its next renewal
  Price(kPrice, now_);
  EXPECT_EQ(Ask(friend_, 13).code, "invalid_request");
  Object body;
  body.set("public_key", friend_.public_key);
  body.set("periods", int64_t{1});
  Envelope(body, now_, friend_.Sign(BuildRelayPayQuoteSignBytes(kAudience, friend_.public_key, 2, now_)));
  EXPECT_EQ(Call("pay-quote", body).status, 401) << "signed for 2 periods, asking 1";
}

TEST_F(RelayPaymentsTest, FourKeptQuotesPerAccountThenBusy) {
  ASSERT_EQ(Register(friend_, Invite(friend_)).status, 200); // before the price: kept until its next renewal
  Price(kPrice, now_);
  for (uint64_t periods = 1; periods <= relay::kMaxQuotesPerAccount; ++periods) {
    EXPECT_EQ(Quote(friend_, periods).state, RelayPayState::kPending);
  }
  EXPECT_EQ(Ask(friend_, 5).code, "busy");
  EXPECT_EQ(Ask(friend_, 5).status, 503);
  EXPECT_EQ(Quote(friend_, 1).state, RelayPayState::kPending) << "a kept one is still given";
}

TEST_F(RelayPaymentsTest, NoQuoteWhileTheLedgerCantBeRead) {
  ASSERT_EQ(Register(friend_, Invite(friend_)).status, 200); // before the price: kept until its next renewal
  Price(kPrice, now_);
  ledger_->fail = true;
  const auto answer = Ask(friend_, 1);
  EXPECT_EQ(answer.code, "payment_unavailable");
  EXPECT_EQ(answer.status, 503);
  EXPECT_EQ(Quote(friend_, 0).state, RelayPayState::kNone) << "the status still answers";
  ledger_->fail = false;
  EXPECT_EQ(Quote(friend_, 1).state, RelayPayState::kPending);
}

// PAYMENT.md § Registering with a priced relay.
TEST_F(RelayPaymentsTest, OnAPricedRelayRegisteringNeedsPaidTimeAndEndsByIt) {
  Price(kPrice, now_);
  const auto refused = Register(stranger_, Invite(stranger_));
  EXPECT_EQ(refused.status, 402);
  EXPECT_EQ(refused.code, "payment_required");

  const auto quote = core::RelayPayQuoteFromJson(Ask(stranger_, 1, Invite(stranger_)).body).value();
  PayInFull(quote);
  const int64_t paid_until = store_->PaidUntil(stranger_.id).value();
  EXPECT_EQ(paid_until, now_ + relay::kPeriodMs);
  ASSERT_EQ(Register(stranger_, Invite(stranger_)).status, 200);
  EXPECT_EQ(registrations_->Find(stranger_.id)->expires_at_ms, paid_until) << "no later than the paid time";

  now_ = paid_until;
  EXPECT_EQ(Register(stranger_, Invite(stranger_)).code, "payment_required") << "paid time is over";
}

TEST_F(RelayPaymentsTest, TheOwnerPaysNothing) {
  Price(kPrice, now_);
  EXPECT_EQ(Register(owner_).status, 200);
  EXPECT_NE(Renew(owner_).code, "payment_required");
}

TEST_F(RelayPaymentsTest, AFriendFromBeforeThePriceRenewsOnlyWithPaidTime) {
  ASSERT_EQ(Register(friend_, Invite(friend_)).status, 200);
  EXPECT_NE(Renew(friend_).code, "payment_required") << "free";
  Price(kPrice, now_);
  EXPECT_TRUE(registrations_->Find(friend_.id)) << "pricing ends no registration";
  EXPECT_EQ(Renew(friend_).code, "payment_required");
  PayInFull(Quote(friend_, 1));
  EXPECT_NE(Renew(friend_).code, "payment_required");
}

TEST_F(RelayPaymentsTest, NoQuoteWhileThePayToAccountIsMissing) {
  ASSERT_EQ(Register(friend_, Invite(friend_)).status, 200);
  Price(kPrice, now_);
  ledger_->missing_account = kPayTo;
  const auto answer = Ask(friend_, 1);
  EXPECT_EQ(answer.code, "payment_unavailable");
  EXPECT_NE(answer.body.getString("error").value_or("").find("does not exist"), std::string::npos);
}

} // namespace
