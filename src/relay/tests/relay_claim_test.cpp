// Claiming a new node (pp-specs contracts/relay/CLAIM.md), the node's side: the one-time secret, `claim_request`'s
// card and `claim`'s checks, driven by core's NodeClaimClient over an in-process transport to the call router.

#include "relay/RelayClaim.h"
#include "relay/RelayIdentity.h"
#include "relay/RelayOperator.h"

#include "common/ValueJson.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/TypedBlob.h"
#include "core/net/NodeClaimClient.h"
#include "core/net/NodeClaimCode.h"
#include "core/net/certificate/RelayOwnership.h"
#include "crypto/PeerId.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <chrono>
#include <filesystem>
#include <memory>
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
const std::string kAddr = "/ip4/192.168.1.20/udp/4001/quic-v1";
/** A relay holding the node's reservation (a PeerId; LINK.md's `relays`). */
const std::string kRelay = "QmXsqpSGJBw3c6nzQT4oiftb7ucmEr93tfi3QsjRLPDzjR";

relay::OperatorKey KeyOf(const uint8_t seed) {
  relay::OperatorKey key;
  key.seed = core::ByteVector(crypto::kMlDsa65SeedBytes, seed);
  key.pair = MlDsa::GenerateKeyPairFromSeed(key.seed).value();
  key.typed_public_key = TypedSigningPublicKey(key.pair.public_key).value();
  return key;
}

std::string AccountOf(const relay::OperatorKey& key) {
  return AccountIdFromMlDsaPublicKey(key.pair.public_key).value();
}

RelayAuthSigner SignerOf(const relay::OperatorKey& key) {
  return [secret = key.pair.secret_key](const std::vector<uint8_t>& bytes) -> Roe<std::string> {
    auto signature = MlDsa::Sign(secret, core::ByteVector(bytes.begin(), bytes.end()));
    if (!signature) {
      return signature.error();
    }
    return Base64Encode(*signature);
  };
}

/** The app's Amp channel to the node, in process: each call is a frame to the router, its answer read back. */
class RouterTransport : public core::IRelayTransport {
public:
  RouterTransport(const relay::RelayCallRouter& router, std::string caller) : router_(router), caller_(caller) {}

  Roe<core::RelayAnswer> Call(const std::string_view op, const Object& body) override {
    Object frame;
    frame.set("op", std::string(op));
    frame.set("body", body);
    const std::string text = DumpJson(frame);
    const relay::RelayAnswer answer = router_.Route(caller_, {text.begin(), text.end()});
    Object out = answer.body;
    if (!answer.code.empty()) {
      out.set("code", answer.code);
    }
    return core::RelayAnswer{.status = answer.status, .body = DumpJson(out)};
  }

private:
  const relay::RelayCallRouter& router_;
  std::string caller_;
};

/** A node with no certificate: its transport key, its relay folder, and the claim calls on a router. */
class RelayClaimTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    const auto pair = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, 0x51)).value();
    transport_typed_ = TypedSigningPublicKey(pair.public_key).value();
    peer_id_ = crypto::PeerIdFromMlDsaPublicKey(pair.public_key).value();
    relay_dir_ = (root_ / "relay").string();
    fs::create_directories(relay_dir_);
    claim_ = std::make_shared<relay::RelayClaim>([this] { return now_; });
    relay::AddClaimCalls(router_, claim_,
                         relay::RelayClaimContext{.work_dir = relay_dir_,
                                                  .peer_id = peer_id_,
                                                  .transport_typed = transport_typed_,
                                                  .addrs = [] { return std::vector<std::string>{kAddr}; },
                                                  .relays = [] { return std::vector<std::string>{kRelay}; },
                                                  .clock = [this] { return now_; }});
    client_ = NodeClaimClient{std::make_shared<RouterTransport>(router_, "QmApp"), peer_id_};
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }

  /** The certificate the app makes: this node's keys, signed by `signer`, naming `owner`. */
  std::string CertificateFor(const relay::OperatorKey& signer, const std::string& owner) {
    auto signing = relay::LoadOrCreateRelaySigningKey(relay_dir_);
    EXPECT_TRUE(signing);
    const relay::RelayHostKeys keys{transport_typed_, signing.valueOr(core::ByteVector{}), peer_id_};
    return relay::SelfCertifyRelay(signer, keys, nullptr, now_, owner).value();
  }

  NodeClaim ClaimBy(const relay::OperatorKey& account, const std::string& secret, const std::string& certificate) {
    return NodeClaim{.account_id = AccountOf(account),
                     .public_key_b64 = Base64Encode(account.typed_public_key),
                     .secret = secret,
                     .certificate_b64 = certificate};
  }

  Roe<NodeClaimResult> Send(const NodeClaim& claim, const relay::OperatorKey& signer) {
    return client_.Claim(claim, SignerOf(signer), now_);
  }

  bool Installed() const { return fs::exists(fs::path(relay_dir_) / relay::kRelayCertificateFileName); }

  const fs::path root_ =
      fs::temp_directory_path() /
      ("pp_node_relay_claim_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  int64_t now_ = kNow;
  core::ByteVector transport_typed_;
  std::string peer_id_;
  std::string relay_dir_;
  relay::RelayCallRouter router_;
  std::shared_ptr<relay::RelayClaim> claim_;
  const relay::OperatorKey account_ = KeyOf(0x63);
  NodeClaimClient client_{std::make_shared<RouterTransport>(router_, "QmApp"), ""};
};

} // namespace

// CLAIM.md § The secret: made when shown, the same while live, renewed past its 30 minutes; none once claimed.
TEST_F(RelayClaimTest, TheSecretLivesThirtyMinutesAndIsComparedWhole) {
  EXPECT_EQ(claim_->SecretEnds(), 0) << "none until shown";
  const std::string secret = claim_->Secret();
  EXPECT_TRUE(IsNodeClaimSecret(secret));
  EXPECT_EQ(claim_->Secret(), secret) << "the same while live";
  EXPECT_EQ(claim_->SecretEnds(), kNow + relay::kClaimSecretLifeMs);
  EXPECT_TRUE(claim_->SecretMatches(secret));
  EXPECT_FALSE(claim_->SecretMatches(secret.substr(1)));
  EXPECT_FALSE(claim_->SecretMatches(""));

  now_ += relay::kClaimSecretLifeMs;
  EXPECT_FALSE(claim_->SecretMatches(secret)) << "past its 30 minutes";
  EXPECT_NE(claim_->Secret(), secret) << "renewed when shown again";
}

// CLAIM.md § The claim code: the node's PeerId, the live secret and its addresses; none once claimed.
TEST_F(RelayClaimTest, TheClaimCodeNamesTheNodeTheSecretAndItsAddresses) {
  const auto text = relay::RelayClaimCode(*claim_, peer_id_, {kAddr});
  ASSERT_TRUE(text);
  const auto code = FindNodeClaimCode(*text);
  ASSERT_TRUE(code) << code.error().message;
  EXPECT_EQ(code->peer_id, peer_id_);
  EXPECT_EQ(code->secret, claim_->Secret());
  ASSERT_EQ(code->addrs.size(), 1u);
  EXPECT_EQ(code->addrs[0], kAddr + "/p2p/" + peer_id_);

  EXPECT_TRUE(code->relays.empty()) << "a node holding no reservation names no relay";

  claim_->Took(nullptr);
  EXPECT_FALSE(relay::RelayClaimCode(*claim_, peer_id_, {kAddr})) << "no code once claimed";
}

// LINK.md § Writing it: a relayed node's code names its relays (not itself, no repeat), the QR form at most 2.
TEST_F(RelayClaimTest, ARelayedNodesClaimCodeNamesItsRelays) {
  const std::string second = "QmUBEvo8jpbUmBmHoohRWos7oCbfjuvMiRUamViEsyBU57";
  const std::string third = "QmShU9imVAwranYipSPry9aZBT6QXQ6pCw8A3fYg4uzeSX";
  const auto text = relay::RelayClaimCode(*claim_, peer_id_, {kAddr}, {kRelay, peer_id_, kRelay, second, third});
  ASSERT_TRUE(text);
  const auto code = FindNodeClaimCode(*text);
  ASSERT_TRUE(code) << code.error().message;
  EXPECT_EQ(code->relays, (std::vector<std::string>{kRelay, second, third}));

  const auto qr = relay::RelayClaimCode(*claim_, peer_id_, {kAddr}, {kRelay, second, third}, core::RelayLinkForm::kQr);
  ASSERT_TRUE(qr);
  const auto qr_code = FindNodeClaimCode(*qr);
  ASSERT_TRUE(qr_code) << qr_code.error().message;
  EXPECT_EQ(qr_code->relays, (std::vector<std::string>{kRelay, second}));
}

// `claim_request`: the node's request card, read as an operator reads one.
TEST_F(RelayClaimTest, ClaimRequestAnswersTheNodesCard) {
  const auto request = client_.RequestCard(now_);
  ASSERT_TRUE(request) << request.error().message;
  EXPECT_EQ(request->host.peer_id, peer_id_);
  EXPECT_EQ(request->host.transport_key, transport_typed_);
  EXPECT_EQ(request->host.signing_key, *relay::LoadOrCreateRelaySigningKey(relay_dir_));
  EXPECT_FALSE(Installed()) << "asking installs nothing";
}

TEST_F(RelayClaimTest, AClaimWithAnOldOrWrongSecretIsRefused) {
  const std::string secret = claim_->Secret();
  const std::string certificate = CertificateFor(account_, AccountOf(account_));

  auto wrong = Send(ClaimBy(account_, NewNodeClaimSecret(), certificate), account_);
  ASSERT_TRUE(wrong) << wrong.error().message;
  EXPECT_EQ(wrong->outcome, NodeClaimOutcome::kInvalidSecret);

  now_ += relay::kClaimSecretLifeMs;
  auto old = Send(ClaimBy(account_, secret, CertificateFor(account_, AccountOf(account_))), account_);
  ASSERT_TRUE(old) << old.error().message;
  EXPECT_EQ(old->outcome, NodeClaimOutcome::kInvalidSecret);
  EXPECT_FALSE(claim_->Claimed());
  EXPECT_FALSE(Installed());
}

// CLAIM.md § `claim`: the certificate must certify this node (its keys) for the claiming account.
TEST_F(RelayClaimTest, ACertificateNotForThisNodeOrThisAccountIsRefused) {
  const std::string secret = claim_->Secret();
  const relay::OperatorKey other = KeyOf(0x64);

  auto other_owner = Send(ClaimBy(account_, secret, CertificateFor(account_, AccountOf(other))), account_);
  ASSERT_TRUE(other_owner) << other_owner.error().message;
  EXPECT_EQ(other_owner->outcome, NodeClaimOutcome::kInvalidCertificate);

  auto no_owner = Send(ClaimBy(account_, secret, CertificateFor(account_, "")), account_);
  ASSERT_TRUE(no_owner) << no_owner.error().message;
  EXPECT_EQ(no_owner->outcome, NodeClaimOutcome::kInvalidCertificate);

  const relay::RelayHostKeys other_signing{transport_typed_, other.typed_public_key, peer_id_};
  const std::string not_this_relay =
      relay::SelfCertifyRelay(account_, other_signing, nullptr, now_, AccountOf(account_)).value();
  auto wrong_key = Send(ClaimBy(account_, secret, not_this_relay), account_);
  ASSERT_TRUE(wrong_key) << wrong_key.error().message;
  EXPECT_EQ(wrong_key->outcome, NodeClaimOutcome::kInvalidCertificate);

  auto unreadable = Send(ClaimBy(account_, secret, Base64Encode(core::ByteVector{0x02, 0x01})), account_);
  ASSERT_TRUE(unreadable) << unreadable.error().message;
  EXPECT_EQ(unreadable->outcome, NodeClaimOutcome::kInvalidCertificate);

  EXPECT_TRUE(claim_->SecretMatches(secret)) << "a refused claim does not spend the secret";
  EXPECT_FALSE(Installed());
}

// PROTOCOL.md's signed-call checks come first: the key must be account_id's and sign the call for this node.
TEST_F(RelayClaimTest, AClaimNotSignedByTheAccountForThisNodeIsRefused) {
  const std::string secret = claim_->Secret();
  const std::string certificate = CertificateFor(account_, AccountOf(account_));

  EXPECT_FALSE(Send(ClaimBy(account_, secret, certificate), KeyOf(0x64))) << "signed by another key";

  NodeClaim borrowed = ClaimBy(account_, secret, certificate);
  borrowed.public_key_b64 = Base64Encode(KeyOf(0x64).typed_public_key);
  EXPECT_FALSE(Send(borrowed, KeyOf(0x64))) << "a key that is not account_id's";

  NodeClaimClient elsewhere{std::make_shared<RouterTransport>(router_, "QmApp"), "QmAnotherNode"};
  EXPECT_FALSE(elsewhere.Claim(ClaimBy(account_, secret, certificate), SignerOf(account_), now_))
      << "signed for another node";

  EXPECT_FALSE(claim_->Claimed());
  EXPECT_TRUE(claim_->SecretMatches(secret));
}

// The claim takes: the certificate installed, the secret spent, the link answered; a second claim finds an owner.
TEST_F(RelayClaimTest, AClaimInstallsTheCertificateOnce) {
  const std::string secret = claim_->Secret();
  const std::string certificate = CertificateFor(account_, AccountOf(account_));

  auto took = Send(ClaimBy(account_, secret, certificate), account_);
  ASSERT_TRUE(took) << took.error().message;
  ASSERT_EQ(took->outcome, NodeClaimOutcome::kClaimed);
  EXPECT_EQ(took->link.peer_id, peer_id_);
  ASSERT_EQ(took->link.addrs.size(), 1u);
  EXPECT_EQ(took->link.addrs[0], kAddr + "/p2p/" + peer_id_);
  EXPECT_EQ(took->link.relays, std::vector<std::string>{kRelay}) << "a relayed node's link names its relays";

  EXPECT_TRUE(Installed());
  ASSERT_TRUE(claim_->Certificate());
  EXPECT_EQ(claim_->Certificate()->relay_id, took->link.relay_id);
  EXPECT_EQ(RelayCertificateOwner(*claim_->Certificate()), AccountOf(account_));
  // The owner's key is kept beside it: what the owner's offers are checked with (projects/relay-payment RP002).
  EXPECT_EQ(relay::KeptRelayOwnerKey(relay_dir_, AccountOf(account_)), Base64Encode(account_.typed_public_key));
  EXPECT_EQ(claim_->Secret(), "") << "spent";
  EXPECT_TRUE(claim_->TakeClaimed()) << "the node restarts its services once";
  EXPECT_FALSE(claim_->TakeClaimed());

  auto again = Send(ClaimBy(account_, secret, certificate), account_);
  ASSERT_TRUE(again) << again.error().message;
  EXPECT_EQ(again->outcome, NodeClaimOutcome::kAlreadyClaimed);
  EXPECT_FALSE(client_.RequestCard(now_)) << "no card once claimed";
}

// CLAIM.md § The secret: a node may cap the claim calls; past the cap, `busy` until the minute has passed.
TEST_F(RelayClaimTest, TooManyClaimCallsAreBusy) {
  const std::string secret = claim_->Secret();
  const std::string certificate = CertificateFor(account_, AccountOf(account_));
  for (size_t i = 0; i < relay::kClaimCallsPerMinute; ++i) {
    auto wrong = Send(ClaimBy(account_, NewNodeClaimSecret(), certificate), account_);
    ASSERT_TRUE(wrong) << wrong.error().message;
    ASSERT_EQ(wrong->outcome, NodeClaimOutcome::kInvalidSecret);
  }
  auto busy = Send(ClaimBy(account_, secret, certificate), account_);
  ASSERT_TRUE(busy) << busy.error().message;
  EXPECT_EQ(busy->outcome, NodeClaimOutcome::kBusy);
  EXPECT_FALSE(client_.RequestCard(now_)) << "claim_request shares the cap";

  now_ += 60 * 1000;
  auto took = Send(ClaimBy(account_, secret, certificate), account_);
  ASSERT_TRUE(took) << took.error().message;
  EXPECT_EQ(took->outcome, NodeClaimOutcome::kClaimed);
}

// The code is read at home: private IPv4 first. The link is kept and shared: verified addresses first.
TEST(RelayClaimAddressesTest, TheCodeListsHomeAddressesFirstAndTheLinkVerifiedOnesFirst) {
  const std::vector<std::string> listen = {"/ip6/2600:1700::5/udp/4001/adp/2", "/ip4/192.168.1.20/udp/4001/adp/2",
                                           "/ip4/172.20.0.5/udp/4001/adp/2", "/ip4/100.70.0.1/udp/4001/adp/2"};
  const std::vector<std::string> advertised = {"/ip6/2600:1700::5/udp/4001/adp/2"};
  EXPECT_EQ(relay::ClaimCodeAddresses(listen, advertised),
            (std::vector<std::string>{"/ip4/192.168.1.20/udp/4001/adp/2", "/ip4/172.20.0.5/udp/4001/adp/2",
                                      "/ip6/2600:1700::5/udp/4001/adp/2", "/ip4/100.70.0.1/udp/4001/adp/2"}));
  EXPECT_EQ(relay::ClaimLinkAddresses(listen, advertised),
            (std::vector<std::string>{"/ip6/2600:1700::5/udp/4001/adp/2", "/ip4/192.168.1.20/udp/4001/adp/2",
                                      "/ip4/172.20.0.5/udp/4001/adp/2"}))
      << "no carrier-NAT or other non-home address in the link";
  EXPECT_EQ(relay::ClaimCodeAddresses({"/ip4/192.168.1.20/udp/4001/adp/2"}, {}),
            (std::vector<std::string>{"/ip4/192.168.1.20/udp/4001/adp/2"}))
      << "a home without IPv6 and nothing verified: its LAN address";
  // A router mapping nobody verified (projects/home-node DESIGN § 8): a hint after what was verified.
  const std::vector<std::string> hints = {"/ip4/198.51.100.7/udp/43786/adp/2"};
  EXPECT_EQ(relay::ClaimLinkAddresses({"/ip4/192.168.1.20/udp/4001/adp/2"}, {}, hints),
            (std::vector<std::string>{"/ip4/198.51.100.7/udp/43786/adp/2", "/ip4/192.168.1.20/udp/4001/adp/2"}));
  EXPECT_EQ(relay::ClaimCodeAddresses({"/ip4/192.168.1.20/udp/4001/adp/2"}, {}, hints),
            (std::vector<std::string>{"/ip4/192.168.1.20/udp/4001/adp/2", "/ip4/198.51.100.7/udp/43786/adp/2"}))
      << "the code is read at home: the LAN address first";
}

// Claimed, not yet restarted: the old services answer `busy` with a retry, relay_identity still answers.
TEST_F(RelayClaimTest, AfterTheClaimOtherCallsAreBusyUntilTheRestart) {
  router_.Add("echo", [](const std::string&, const Object&) { return relay::RelayAnswer{}; });
  router_.Add("relay_identity", [](const std::string&, const Object&) { return relay::RelayAnswer{}; });
  RouterTransport transport(router_, "QmApp");
  ASSERT_EQ(transport.Call("echo", Object{})->status, 200) << "before a claim: served";

  auto took = Send(ClaimBy(account_, claim_->Secret(), CertificateFor(account_, AccountOf(account_))), account_);
  ASSERT_TRUE(took) << took.error().message;
  ASSERT_EQ(took->outcome, NodeClaimOutcome::kClaimed);

  const auto busy = transport.Call("echo", Object{});
  ASSERT_TRUE(busy);
  EXPECT_EQ(busy->status, 503);
  const auto body = TryParseObject(busy->body);
  ASSERT_TRUE(body);
  EXPECT_EQ(body->getString("code").value_or(""), "busy");
  EXPECT_EQ(body->getIf<int64_t>("retry_after_s").value_or(0), 1);
  EXPECT_EQ(transport.Call("relay_identity", Object{})->status, 200);
}
