// The mailbox's calls (pp-specs contracts/relay/PROTOCOL.md, AMP.md; projects/node-relay NR3) as a client signs them:
// sends from contacts (a grant), strangers (the floor, the first-contact quotas) and senders not registered here (their
// key), polls with the HTTPS relay's cursors, soft acks, clears, stream history, and watch told of new mail.

#include "node/mailbox/MailboxCalls.h"

#include "core/base/Iso8601.h"
#include "common/ValueJson.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/TypedBlob.h"
#include "core/net/RelayMailboxSignPayload.h"
#include "core/people/AccountCard.h"
#include "core/people/RelayGrantSigner.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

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
constexpr char kAudience[] = "QmTheRelaysPeerId";

struct Account {
  core::MlDsaKeyPair keys;
  std::string public_key;
  std::string id;
  explicit Account(const uint8_t seed) {
    keys = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, seed)).value();
    public_key = Base64Encode(TypedSigningPublicKey(keys.public_key).value());
    id = AccountIdFromMlDsaPublicKey(keys.public_key).value();
  }
  std::string Sign(const core::ByteVector& bytes) const {
    return Base64Encode(SignTyped(keys.secret_key, bytes).value());
  }
  /** A bare ML-DSA-65 signature, as IdentityStore::SignBytes gives (IssueRelayGrant types it itself). */
  std::string SignBare(const std::vector<uint8_t>& bytes) const {
    const core::ByteVector typed = SignTyped(keys.secret_key, core::ByteVector(bytes.begin(), bytes.end())).value();
    return Base64Encode(core::ByteVector(typed.begin() + 1, typed.end()));
  }
};

/** A watch's stream as the endpoint gives it: the frames it got, and whether it is open. */
class FakeStream final : public relay::RelayStream {
public:
  void Send(const Object& frame) override {
    const std::lock_guard<std::mutex> lock(mu);
    frames.push_back(frame.getString("op").value_or(""));
  }
  bool Open() const override { return open.load(); }
  std::mutex mu;
  std::vector<std::string> frames;
  std::atomic<bool> open{true};
};

class MailboxCallsTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    auto registrations = relay::RegistrationStore::Open((dir_ / "relay").string(), [this] { return now_; });
    ASSERT_TRUE(registrations);
    registration_store_ = std::shared_ptr<relay::RegistrationStore>(std::move(*registrations));
    Registered(alice_);
    Registered(bob_);
    auto store = mailbox::MailboxStore::Open((dir_ / "mailbox").string(), mailbox::MailboxLimits{.max_records = 5},
                                             [this] { return now_; });
    ASSERT_TRUE(store);
    store_ = std::shared_ptr<mailbox::MailboxStore>(std::move(*store));
    relay::RelayRegistrations registrations_view(
        registration_store_,
        relay::RelayRegistrations::Options{
            .audience = kAudience, .relay_id = "relay:x", .owner = alice_.id, .clock = [this] { return now_; }});
    calls_ = std::make_unique<mailbox::MailboxCalls>(mailbox::MailboxCalls::Deps{
        .store = store_, .registrations = registrations_view, .audience = kAudience, .clock = [this] { return now_; }});
    calls_->AddTo(router_);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }
  void Registered(const Account& account, const std::string& card = {}, const bool collect_only = false) {
    relay::Registration r;
    r.account_id = account.id;
    r.registration_id = "reg-" + account.id;
    r.public_key = account.public_key;
    r.kem_public_key = "k";
    r.account_card = card;
    r.registered_at_ms = now_;
    r.expires_at_ms = now_ + 90LL * 24 * 60 * 60 * 1000;
    r.collect_only = collect_only;
    ASSERT_TRUE(registration_store_->PutRegistration(r));
  }
  relay::RelayAnswer Call(const std::string& op, const Object& body) {
    Object frame;
    frame.set("op", op);
    frame.set("body", body);
    const std::string text = DumpJson(frame);
    return router_.Route("QmCaller", {text.begin(), text.end()});
  }
  void Envelope(Object& body, const std::string& signature) {
    body.set("sign_version", int64_t{4});
    body.set("audience", kAudience);
    body.set("timestamp", now_);
    body.set("signature", signature);
  }
  Object SendBody(const Account& from, const Account& to, const uint64_t index_key, const std::string& stream = "s1") {
    Object body;
    body.set("sender_account_id", from.id);
    body.set("recipient_account_id", to.id);
    body.set("stream_id", stream);
    body.set("index_key", static_cast<int64_t>(index_key));
    body.set("blob_b64", Base64Encode(core::ByteVector{1, 2, static_cast<uint8_t>(index_key)}));
    Envelope(body, from.Sign(BuildMailboxSendSignBytes(kAudience, from.id, to.id, stream, index_key, now_)));
    return body;
  }
  /** A send from a contact of `to` (its grant). */
  relay::RelayAnswer SendAsContact(const Account& from, const Account& to, const uint64_t index_key) {
    Object body = SendBody(from, to, index_key);
    const auto grant = IssueRelayGrant(
        to.id, from.id, now_, [&](const std::vector<uint8_t>& bytes) { return Roe<std::string>(to.SignBare(bytes)); });
    EXPECT_TRUE(grant) << (grant ? "" : grant.error().message);
    body.set("grant", RelayGrantToJson(*grant));
    return Call("send", body);
  }
  relay::RelayAnswer Poll(const Account& who, const std::string& cursor = "") {
    Object body;
    body.set("requester_account_id", who.id);
    body.set("cursor", cursor);
    Envelope(body, who.Sign(BuildMailboxPollSignBytes(kAudience, who.id, cursor, now_)));
    return Call("poll_inbox", body);
  }
  size_t Messages(const relay::RelayAnswer& answer) {
    const Array* messages = answer.body.getArray("messages");
    return messages ? messages->elements.size() : 0;
  }

  fs::path dir_ = fs::temp_directory_path() /
                  ("pp-mailbox-calls-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  int64_t now_ = kNow;
  Account alice_{0x01};
  Account bob_{0x02};
  Account carol_{0x03}; // registered nowhere here
  std::shared_ptr<relay::RegistrationStore> registration_store_;
  std::shared_ptr<mailbox::MailboxStore> store_;
  std::unique_ptr<mailbox::MailboxCalls> calls_;
  relay::RelayCallRouter router_;
};

} // namespace

TEST_F(MailboxCallsTest, AContactsSendIsPolledWithTheRelaysCursor) {
  const auto sent = SendAsContact(bob_, alice_, 1);
  ASSERT_EQ(sent.status, 200) << sent.body.getString("error").value_or("");
  EXPECT_EQ(sent.body.getIf<bool>("success"), true);
  ASSERT_EQ(SendAsContact(bob_, alice_, 2).status, 200);
  ASSERT_EQ(SendAsContact(bob_, alice_, 2).status, 200) << "a duplicate still succeeds";

  const auto page = Poll(alice_);
  ASSERT_EQ(page.status, 200) << page.body.getString("error").value_or("");
  ASSERT_EQ(Messages(page), 2u) << "the duplicate stored once";
  const Object* first = asObject(page.body.getArray("messages")->elements[0]);
  EXPECT_EQ(first->getString("sender_account_id").value_or(""), bob_.id);
  EXPECT_EQ(first->getIf<int64_t>("index_key"), 1);
  EXPECT_EQ(first->getIf<int64_t>("created_at"), kNow);
  const std::string cursor = page.body.getString("next_cursor").value_or("");
  EXPECT_EQ(mailbox::DecodeCursor(cursor), 2u);
  EXPECT_EQ(Messages(Poll(alice_, cursor)), 0u) << "nothing after the cursor";
  EXPECT_EQ(Messages(Poll(alice_, "garbage")), 2u) << "another relay's cursor: from the start";
}

TEST_F(MailboxCallsTest, ARecipientNotTakingMailHereSendsTheSenderOn) {
  EXPECT_EQ(SendAsContact(bob_, carol_, 1).code, "recipient_not_registered");
  Registered(carol_, {}, /*collect_only=*/true);
  EXPECT_EQ(SendAsContact(bob_, carol_, 1).code, "recipient_not_registered") << "collect-only takes no new mail";
  EXPECT_EQ(Messages(Poll(carol_)), 0u);
  EXPECT_EQ(Poll(carol_).status, 200) << "but it still collects";
}

TEST_F(MailboxCallsTest, ASenderNotRegisteredHereSendsItsKey) {
  Object body = SendBody(carol_, alice_, 1);
  EXPECT_EQ(Call("send", body).code, "sender_key_required");
  body.set("sender_public_key_b64", bob_.public_key);
  EXPECT_EQ(Call("send", body).status, 401) << "another account's key";
  body.set("sender_public_key_b64", carol_.public_key);
  EXPECT_EQ(Call("send", body).status, 200) << "a stranger within its quota";
}

TEST_F(MailboxCallsTest, AStrangerPaysTheFloorOrFitsItsQuota) {
  for (uint64_t i = 1; i <= mailbox::kStrangerPerPairPerHour; ++i) {
    // Bob is a stranger to Alice: no grant. Each send its own index key, so none is a duplicate.
    ASSERT_EQ(Call("send", SendBody(bob_, alice_, i)).status, i <= 5 ? 200 : 503) << i; // 5: the test's mailbox cap
  }
  EXPECT_EQ(Call("send", SendBody(bob_, alice_, 99)).code, "stranger_quota_exceeded");
  now_ += 60LL * 60 * 1000 + 1;
  EXPECT_NE(Call("send", SendBody(bob_, alice_, 100)).code, "stranger_quota_exceeded") << "an hour on";
}

TEST_F(MailboxCallsTest, AFullMailboxIsBusyAndAGrantThatDoesNotHoldRefuses) {
  for (uint64_t i = 1; i <= 5; ++i) {
    ASSERT_EQ(SendAsContact(bob_, alice_, i).status, 200);
  }
  EXPECT_EQ(SendAsContact(bob_, alice_, 6).code, "busy");
  Object body = SendBody(bob_, alice_, 7);
  const auto grant = IssueRelayGrant(alice_.id, carol_.id, now_, [&](const std::vector<uint8_t>& bytes) {
    return Roe<std::string>(alice_.SignBare(bytes));
  });
  body.set("grant", RelayGrantToJson(*grant));
  EXPECT_EQ(Call("send", body).code, "invalid_grant") << "Carol's grant on Bob's send";
}

TEST_F(MailboxCallsTest, ClearDeletesBeforeItsTimeAndAckIsSoft) {
  ASSERT_EQ(SendAsContact(bob_, alice_, 1).status, 200);
  now_ += 1000;
  ASSERT_EQ(SendAsContact(bob_, alice_, 2).status, 200);
  Object ack;
  ack.set("requester_account_id", alice_.id);
  ack.set("cursor", mailbox::EncodeCursor(2));
  Envelope(ack, alice_.Sign(BuildMailboxAckSignBytes(kAudience, alice_.id, mailbox::EncodeCursor(2), now_)));
  EXPECT_EQ(Call("ack_inbox", ack).body.getIf<int64_t>("deleted"), 0);
  EXPECT_EQ(Messages(Poll(alice_)), 2u) << "siblings share one mailbox: nothing deleted";

  const std::string before = FormatIso8601UnixMs(kNow + 500);
  Object clear;
  clear.set("requester_account_id", alice_.id);
  clear.set("before_created_at", before);
  Envelope(clear, alice_.Sign(BuildMailboxClearSignBytes(kAudience, alice_.id, before, now_)));
  EXPECT_EQ(Call("clear_inbox", clear).body.getIf<int64_t>("deleted"), 1);
  EXPECT_EQ(Messages(Poll(alice_)), 1u);
}

TEST_F(MailboxCallsTest, StreamHistoryReadsOneSendersStreamByIndexKey) {
  for (uint64_t i = 1; i <= 4; ++i) {
    ASSERT_EQ(SendAsContact(bob_, alice_, i).status, 200);
  }
  MailboxStreamHistoryFields fields{alice_.id, bob_.id, "s1", 2, std::nullopt, 2, false};
  Object body;
  body.set("requester_account_id", alice_.id);
  body.set("sender_account_id", bob_.id);
  body.set("stream_id", "s1");
  body.set("min_index_key", int64_t{2});
  body.set("limit", int64_t{2});
  body.set("order", "asc");
  Envelope(body, alice_.Sign(BuildMailboxStreamHistorySignBytes(kAudience, fields, now_)));
  const auto answer = Call("stream_history", body);
  ASSERT_EQ(answer.status, 200) << answer.body.getString("error").value_or("");
  EXPECT_EQ(Messages(answer), 2u);
  EXPECT_EQ(answer.body.getIf<bool>("has_more"), true);
  EXPECT_EQ(answer.body.getObject("cursor")->getIf<int64_t>("next_min_index_key"), 4);
}

TEST_F(MailboxCallsTest, AWatchIsToldOfNewMailAndOnlyWhileOpen) {
  Object body;
  body.set("requester_account_id", alice_.id);
  body.set("cursor", "");
  Envelope(body, alice_.Sign(BuildMailboxPollSignBytes(kAudience, alice_.id, "", now_)));
  auto stream = std::make_shared<FakeStream>();
  Object frame;
  frame.set("op", "watch");
  frame.set("body", body);
  const std::string text = DumpJson(frame);
  const auto answer = router_.RouteMaybeHeld("QmCaller", {text.begin(), text.end()}, [&] { return stream; });
  EXPECT_FALSE(answer.has_value()) << "held";
  EXPECT_EQ(calls_->Watching(alice_.id), 1u);

  ASSERT_EQ(SendAsContact(bob_, alice_, 1).status, 200);
  ASSERT_EQ(SendAsContact(bob_, alice_, 1).status, 200); // a duplicate: no second mail
  {
    const std::lock_guard<std::mutex> lock(stream->mu);
    EXPECT_EQ(stream->frames, std::vector<std::string>{"mail"});
  }
  stream->open = false;
  EXPECT_EQ(calls_->Watching(alice_.id), 0u);

  body.set("audience", "QmAnotherRelay");
  frame.set("body", body);
  const std::string refused = DumpJson(frame);
  const auto wrong = router_.RouteMaybeHeld("QmCaller", {refused.begin(), refused.end()},
                                            [] { return std::make_shared<FakeStream>(); });
  ASSERT_TRUE(wrong.has_value()) << "a refused watch is answered";
  EXPECT_EQ(wrong->code, "wrong_audience");
}

TEST_F(MailboxCallsTest, TheOwnersRevokeCanDeleteAnInviteesMail) {
  ASSERT_EQ(SendAsContact(alice_, bob_, 1).status, 200);
  calls_->DeleteMailOf(bob_.id);
  EXPECT_EQ(Messages(Poll(bob_)), 0u);
}

TEST(MailboxCursorTest, CursorsAreTheHttpsRelaysForm) {
  EXPECT_EQ(mailbox::EncodeCursor(42), "YzE6NDI"); // base64url("c1:42")
  EXPECT_EQ(mailbox::DecodeCursor("YzE6NDI"), 42u);
  EXPECT_EQ(mailbox::DecodeCursor(""), 0u);
  EXPECT_EQ(mailbox::DecodeCursor("YzI6NDI"), 0u) << "another version";
}

TEST_F(MailboxCallsTest, ASendersSendsAreLimitedEachMinute) {
  for (size_t i = 1; i <= mailbox::kSendsPerAccountPerMinute; ++i) {
    const auto answer = SendAsContact(bob_, alice_, i);
    ASSERT_TRUE(answer.status == 200 || answer.code == "busy") << i << " " << answer.code; // the test's mailbox holds 5
  }
  EXPECT_EQ(SendAsContact(bob_, alice_, 999).code, "rate_limited");
  now_ += 60 * 1000 + 1;
  EXPECT_NE(SendAsContact(bob_, alice_, 1000).code, "rate_limited") << "a minute on";
}
