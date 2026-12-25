// The mailbox's calls (pp-specs contracts/relay/PROTOCOL.md, AMP.md; projects/node-relay NR3) as a client signs them:
// sends from contacts (a grant), strangers (the floor, the first-contact quotas) and senders not registered here (their
// key), polls with the HTTPS relay's cursors, soft acks, clears, stream history, and watch told of new mail.

#include "node/mailbox/MailboxCalls.h"
#include "node/relay/RelayEndpoint.h"

#include "core/base/Iso8601.h"
#include "common/ValueJson.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/TypedBlob.h"
#include "core/net/RelayMailboxSignPayload.h"
#include "core/people/AccountCard.h"
#include "core/people/RelayGrantSigner.h"
#include "common/metrics/MetricsRegistry.h"
#include "mesh/host/MeshHost.h"
#include "mesh/testing/host_testing.h"
#include "mesh/testing/mesh_test_harness.h"
#include "mesh/testing/raw_json_exchange.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <chrono>
#include <filesystem>
#include <functional>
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
  EXPECT_EQ(Poll(carol_).body.getString("membership").value_or(""), "revoked") << "and is told why (NR008)";
  Registered(alice_);
  EXPECT_FALSE(Poll(alice_).body.getString("membership").has_value()) << "a member's answer is as before";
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

// pp-specs NODE_RELAY_RECORDS § Offer: an ack deletes nothing, and the records it marks read make room when full.
TEST_F(MailboxCallsTest, AFullMailboxMakesRoomFromWhatWasAcked) {
  for (uint64_t i = 1; i <= 5; ++i) {
    ASSERT_EQ(SendAsContact(bob_, alice_, i).status, 200);
  }
  EXPECT_EQ(SendAsContact(bob_, alice_, 6).code, "busy") << "nothing read";
  Object ack;
  ack.set("requester_account_id", alice_.id);
  ack.set("cursor", mailbox::EncodeCursor(1));
  Envelope(ack, alice_.Sign(BuildMailboxAckSignBytes(kAudience, alice_.id, mailbox::EncodeCursor(1), now_)));
  ASSERT_EQ(Call("ack_inbox", ack).status, 200);
  EXPECT_EQ(Messages(Poll(alice_)), 5u) << "the ack deletes nothing";
  EXPECT_EQ(SendAsContact(bob_, alice_, 6).status, 200) << "the read record made room";
  EXPECT_EQ(Messages(Poll(alice_)), 5u);
  EXPECT_EQ(SendAsContact(bob_, alice_, 7).code, "busy") << "unread records alone fill it";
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

/** The mailbox's calls served on a relay endpoint (B), a client (A) speaking to it by hand: for `watch`. */
class MailboxWatchTest : public MailboxCallsTest {
protected:
  void SetUp() override {
    MailboxCallsTest::SetUp();
    auto created = mesh::test::AmpMeshHarness::Create();
    ASSERT_TRUE(static_cast<bool>(created));
    h_ = std::move(*created);
    ASSERT_TRUE(static_cast<bool>(mesh::test::AttachAmpStack(host_b_, std::move(h_->stack_b), h_->ma_b)));
    ASSERT_TRUE(static_cast<bool>(h_->runtime_a->RegisterEndpoint("relay", h_->ma_b)));
    ASSERT_TRUE(static_cast<bool>(h_->runtime_b->RegisterEndpoint("client", h_->ma_a)));
  }
  void TearDown() override {
    endpoint_.Stop();
    calls_->EndWatches(); // the mailbox's Stop: before the mesh stops
    h_->PumpBoth();
    host_b_.Stop();
    MailboxCallsTest::TearDown();
  }
  void Serve(pp::amp::ServedProtocol protocol = relay::RelayEndpoint::Protocol()) {
    ASSERT_TRUE(static_cast<bool>(endpoint_.Start(host_b_, router_, std::move(protocol))));
  }
  std::string WatchFrame(const Account& who, const std::string& audience = kAudience) {
    Object body;
    body.set("requester_account_id", who.id);
    body.set("cursor", "");
    Envelope(body, who.Sign(BuildMailboxPollSignBytes(kAudience, who.id, "", now_)));
    body.set("audience", audience);
    Object frame;
    frame.set("op", "watch");
    frame.set("body", body);
    return DumpJson(frame);
  }
  /** Opens a watch by hand; `while_open` runs once per round until it returns true, the channel still open. */
  mesh::test::RawJsonReplies Watch(const std::string& frame, const std::function<bool()>& while_open,
                                   const size_t want_frames) {
    bool done = false;
    return mesh::test::RawJsonExchange(
        *h_->runtime_a,
        [&] {
          h_->PumpBoth();
          if (!done && while_open) {
            done = while_open();
          }
        },
        "relay", core::kRpcRelayProtocolId, {frame}, want_frames);
  }

  std::unique_ptr<mesh::test::AmpMeshHarness> h_;
  MetricsRegistry metrics_;
  mesh::MeshHost host_b_{mesh::MeshExecutors{}, metrics_};
  relay::RelayEndpoint endpoint_;
};

// AMP.md § watch: a watch is told `{op: "mail"}` of new mail while its channel is open, and dropped when it closes.
TEST_F(MailboxWatchTest, AWatchIsToldOfNewMailAndOnlyWhileOpen) {
  Serve();
  const auto replies = Watch(
      WatchFrame(alice_),
      [&] {
        if (calls_->Watching(alice_.id) != 1) {
          return false;
        }
        EXPECT_EQ(SendAsContact(bob_, alice_, 1).status, 200);
        EXPECT_EQ(SendAsContact(bob_, alice_, 1).status, 200); // a duplicate: no second mail
        return true;
      },
      2);
  ASSERT_EQ(replies.frames.size(), 1u) << "one mail, nothing more";
  EXPECT_EQ(replies.frames.front(), R"({"op":"mail"})");
  EXPECT_FALSE(replies.closed);
  h_->PumpUntil([&] { return calls_->Watching(alice_.id) == 0; });
  EXPECT_EQ(calls_->Watching(alice_.id), 0u) << "the client closed it";
}

TEST_F(MailboxWatchTest, ARefusedWatchIsAnsweredAndClosed) {
  Serve();
  const auto replies = Watch(WatchFrame(alice_, "QmAnotherRelay"), {}, 1);
  ASSERT_EQ(replies.frames.size(), 1u);
  const auto answer = TryParseObject(replies.frames.front());
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ(answer->getString("code").value_or(""), "wrong_audience");
  EXPECT_TRUE(replies.closed);
  EXPECT_EQ(calls_->Watching(alice_.id), 0u);
}

// The endpoint caps held calls; a watch past them is answered `rate_limited` (AMP.md's error shape) and closed.
TEST_F(MailboxWatchTest, AWatchPastTheHeldCapsIsRateLimited) {
  pp::amp::ServedProtocol protocol = relay::RelayEndpoint::Protocol();
  protocol.max_held_per_peer = 1;
  Serve(std::move(protocol));
  mesh::test::RawJsonReplies second;
  (void)Watch(
      WatchFrame(alice_),
      [&] {
        if (calls_->Watching(alice_.id) != 1) {
          return false;
        }
        second = Watch(WatchFrame(bob_), {}, 1);
        return true;
      },
      1);
  ASSERT_EQ(second.frames.size(), 1u);
  const auto answer = TryParseObject(second.frames.front());
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ(answer->getIf<int64_t>("status"), 429);
  EXPECT_EQ(answer->getString("code").value_or(""), "rate_limited");
  EXPECT_TRUE(second.closed);
  EXPECT_EQ(calls_->Watching(bob_.id), 0u);
}

// The mailbox stops before the mesh: its watches close, and a later watch is answered, not held.
TEST_F(MailboxWatchTest, EndWatchesClosesThemAndHoldsNoMore) {
  Serve();
  bool ended = false;
  const auto first = Watch(
      WatchFrame(alice_),
      [&] {
        if (calls_->Watching(alice_.id) != 1) {
          return false;
        }
        calls_->EndWatches();
        ended = true;
        return true;
      },
      1);
  ASSERT_TRUE(ended);
  EXPECT_TRUE(first.closed);
  EXPECT_TRUE(first.frames.empty());
  EXPECT_EQ(calls_->WatchingTotal(), 0u);
  const auto later = Watch(WatchFrame(alice_), {}, 1);
  ASSERT_EQ(later.frames.size(), 1u);
  EXPECT_EQ(TryParseObject(later.frames.front())->getString("code").value_or(""), "busy");
  EXPECT_TRUE(later.closed);
  EXPECT_EQ(calls_->WatchingTotal(), 0u);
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
