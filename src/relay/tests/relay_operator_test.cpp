#include "relay/RelayIdentity.h"
#include "relay/RelayOperator.h"
#include "node/relay/PaymentStore.h"
#include "node/relay/RegistrationStore.h"
#include "core/net/certificate/NodeRelayRecords.h"
#include "node/relay/RelayOperatorCommand.h"

#include "common/ValueJson.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/SignedBytes.h"
#include "core/net/certificate/RelayCertificate.h"
#include "core/crypto/TypedBlob.h"
#include "core/net/RelayLink.h"
#include "core/net/certificate/RelayOwnership.h"
#include "core/people/card/Card.h"
#include "core/people/card/SharedFile.h"

#include "crypto/PeerId.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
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

std::string ReadAll(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

/** A node: its identity key from a seed, a data folder of its own, and the operator key's folder beside it. */
class RelayOperatorTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    const auto pair = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, 0x51)).value();
    node_.transport_typed = TypedSigningPublicKey(pair.public_key).value();
    node_.peer_id = crypto::PeerIdFromMlDsaPublicKey(pair.public_key).value();
    node_.data_dir = (root_ / "data").string();
    node_.relay_dir = (root_ / "data" / "profile" / "relay").string();
    node_.clock = [] { return kNow; };
    fs::create_directories(node_.relay_dir);
    fs::create_directories(root_ / "keys");
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }
  int Run(const std::vector<std::string>& args) {
    out_.str("");
    err_.str("");
    return relay::RunOperatorCommand(args, node_, out_, err_);
  }
  std::shared_ptr<const core::RelayCertificate> Installed() {
    auto read = relay::LoadRelayCertificate((fs::path(node_.relay_dir) / relay::kRelayCertificateFileName).string(),
                                            node_.peer_id, kNow);
    EXPECT_TRUE(read) << (read ? "" : read.error().message);
    return read ? *read : nullptr;
  }

  fs::path root_ = fs::temp_directory_path() /
                   ("pp-relay-operator-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  relay::OperatorNode node_;
  std::ostringstream out_;
  std::ostringstream err_;
};

} // namespace

// projects/node-relay NR012, pp-specs cards SC009: the request is a card of the node's public keys only, signed by the
// relay's signing key, which stays the same.
TEST_F(RelayOperatorTest, TheRequestIsACardOfThisNodesKeysSignedByItsSigningKey) {
  ASSERT_EQ(Run({"request", "--name", "home relay"}), 0) << err_.str();
  const std::string text = out_.str();
  // No secret in a request: no field named for a seed, and not the signing key's seed itself. (The letters alone are
  // no test: the keys and signature are random base64 and spell "seed" now and then.)
  EXPECT_EQ(text.find("\"seed"), std::string::npos) << "no seed field in a request";
  std::string seed_b64;
  for (const char c : ReadAll(fs::path(node_.relay_dir) / relay::kRelaySigningSeedFileName)) {
    if (!std::isspace(static_cast<unsigned char>(c))) {
      seed_b64 += c;
    }
  }
  ASSERT_FALSE(seed_b64.empty());
  EXPECT_EQ(text.find(seed_b64), std::string::npos) << "the signing key's seed is not in a request";
  auto read = ReadCardFile(text, kNow);
  ASSERT_TRUE(read) << read.error().message;
  EXPECT_EQ(read->card.name, "home relay");
  ASSERT_EQ(read->card.entries.size(), 1u);
  const auto* host = std::get_if<CardRelayHost>(&read->card.entries.front());
  ASSERT_NE(host, nullptr) << "a relay-host entry";
  EXPECT_TRUE(host->SignedByHolder());
  EXPECT_EQ(host->peer_id, node_.peer_id);
  EXPECT_EQ(host->transport_key, node_.transport_typed);
  EXPECT_EQ(host->bindings, std::vector<std::string>{"amp"});
  EXPECT_EQ(host->signing_key, *relay::LoadOrCreateRelaySigningKey(node_.relay_dir));
  EXPECT_NE(err_.str().find(*TypedKeyFingerprint(host->signing_key)), std::string::npos)
      << "the fingerprint to compare";

  std::string renamed = text;
  renamed.replace(renamed.find("home relay"), 10, "work relay");
  EXPECT_FALSE(ReadCardFile(renamed, kNow)) << "signed under its name";

  const fs::path file = root_ / "keys" / "request.ppcard";
  ASSERT_EQ(Run({"request", "--out", file.string()}), 0) << err_.str();
  auto again = ReadCardFile(ReadAll(file), kNow);
  ASSERT_TRUE(again) << again.error().message;
  EXPECT_EQ(again->card.name, relay::DefaultRequestCardName(node_.peer_id));
  EXPECT_EQ(std::get<CardRelayHost>(again->card.entries.front()).signing_key, host->signing_key) << "made once";
  const std::string written = ReadAll(file);
  EXPECT_EQ(Run({"request", "--out", file.string(), "--name", "other"}), 1) << "never over another file";
  EXPECT_NE(err_.str().find("exists"), std::string::npos) << err_.str();
  EXPECT_EQ(ReadAll(file), written);

  // A name a card cannot carry: refused, nothing written.
  EXPECT_EQ(Run({"request", "--name", ""}), 1);
  EXPECT_EQ(Run({"request", "--name", std::string(65, 'r')}), 1);
  EXPECT_NE(err_.str().find("1 to 64"), std::string::npos) << err_.str();
#if !defined(_WIN32) // POSIX modes: Windows' std::filesystem only emulates them (an app builds these tests there too)
  EXPECT_EQ(fs::status(fs::path(node_.relay_dir) / relay::kRelaySigningSeedFileName).permissions() &
                (fs::perms::group_all | fs::perms::others_all),
            fs::perms::none)
      << "0600";
#endif
}

TEST_F(RelayOperatorTest, SelfCertifyMakesTheKeyOnceAndEachRunIsTheNextSequence) {
  const std::string key = (root_ / "keys" / "operator.json").string();
  ASSERT_EQ(Run({"self-certify", "--operator-key", key}), 0) << err_.str();
  EXPECT_NE(out_.str().find("Move it off this machine"), std::string::npos);
  const auto first = Installed();
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first->body.sequence, 1u);
  EXPECT_EQ(first->body.Bindings(), kRelayBindingAmp);
  EXPECT_TRUE(first->body.origins.empty());
  const auto key_file = TryParseObject(ReadAll(key));
  ASSERT_TRUE(key_file.has_value());
  EXPECT_EQ(key_file->getString("kind").value_or(""), relay::kOperatorKeyKind) << "relay-operator.mjs's format";

  ASSERT_EQ(Run({"self-certify", "--operator-key", key}), 0) << err_.str();
  EXPECT_EQ(out_.str().find("Move it off"), std::string::npos) << "the key is not new";
  const auto second = Installed();
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(second->body.sequence, 2u);
  EXPECT_EQ(second->relay_id, first->relay_id) << "the same relay";
}

TEST_F(RelayOperatorTest, TheOperatorKeyNeverGoesInsideTheDataFolder) {
  EXPECT_EQ(Run({"self-certify", "--operator-key", (fs::path(node_.data_dir) / "operator.json").string()}), 1);
  EXPECT_NE(err_.str().find("must not be in the node's data folder"), std::string::npos) << err_.str();
  EXPECT_FALSE(fs::exists(fs::path(node_.data_dir) / "operator.json"));
}

TEST_F(RelayOperatorTest, AnotherKeysRelayIsReplacedOnlyWhenAsked) {
  ASSERT_EQ(Run({"self-certify", "--operator-key", (root_ / "keys" / "a.json").string()}), 0) << err_.str();
  const auto a = Installed();
  EXPECT_EQ(Run({"self-certify", "--operator-key", (root_ / "keys" / "b.json").string()}), 1);
  EXPECT_NE(err_.str().find("--new-relay-id"), std::string::npos) << err_.str();
  ASSERT_EQ(Run({"self-certify", "--operator-key", (root_ / "keys" / "b.json").string(), "--new-relay-id"}), 0)
      << err_.str();
  const auto b = Installed();
  ASSERT_NE(b, nullptr);
  EXPECT_NE(b->relay_id, a->relay_id);
  EXPECT_EQ(b->body.sequence, 1u) << "a new relay starts at 1";
  EXPECT_NE(out_.str().find("new relay id"), std::string::npos);
}

TEST_F(RelayOperatorTest, InstallTakesACertificateFileAndNeverALowerOne) {
  const auto key = relay::CreateOperatorKeyFile((root_ / "keys" / "op.json").string());
  ASSERT_TRUE(key);
  auto signing = relay::LoadOrCreateRelaySigningKey(node_.relay_dir);
  ASSERT_TRUE(signing);
  const relay::RelayHostKeys keys{node_.transport_typed, *signing, node_.peer_id};
  const std::string one = *relay::SelfCertifyRelay(*key, keys, nullptr, kNow);
  // As a file the operator app writes: `#` lines, then the base64.
  const fs::path file = root_ / "keys" / "relay.cert";
  std::ofstream(file) << "# made elsewhere\n" << one << "\n";
  ASSERT_EQ(Run({"install", file.string()}), 0) << err_.str();
  const auto held = Installed();
  ASSERT_NE(held, nullptr);
  EXPECT_NE(ReadAll(fs::path(node_.relay_dir) / relay::kRelayCertificateFileName).find("# A pp-node-plus relay"),
            std::string::npos)
      << "says what it is";

  const std::string two = *relay::SelfCertifyRelay(*key, keys, held.get(), kNow);
  std::ofstream(file, std::ios::trunc) << two;
  ASSERT_EQ(Run({"install", file.string()}), 0) << err_.str();
  std::ofstream(file, std::ios::trunc) << one;
  EXPECT_EQ(Run({"install", file.string()}), 1);
  EXPECT_NE(err_.str().find("never lower"), std::string::npos) << err_.str();
  EXPECT_EQ(Installed()->body.sequence, 2u);

  // As a `.ppcert` (pp-specs contracts/sharing/FILES.md): the same certificate in its file.
  const std::string three = *relay::SelfCertifyRelay(*key, keys, Installed().get(), kNow);
  const fs::path shared = root_ / "keys" / "relay.ppcert";
  std::ofstream(shared) << CertificateFileJson(
      {.kind = kCertificateKindRelay, .note = "three", .certificate = *Base64Decode(three)});
  ASSERT_EQ(Run({"install", shared.string()}), 0) << err_.str();
  EXPECT_EQ(Installed()->body.sequence, 3u);
  std::ofstream(shared, std::ios::trunc) << CertificateFileJson(
      {.kind = kCertificateKindBeacon, .note = "", .certificate = *Base64Decode(three)});
  EXPECT_EQ(Run({"install", shared.string()}), 1);
  EXPECT_NE(err_.str().find("not a relay certificate"), std::string::npos) << err_.str();
}

TEST_F(RelayOperatorTest, ACertificateOfAnotherNodeIsRefused) {
  const auto key = relay::CreateOperatorKeyFile((root_ / "keys" / "op.json").string());
  const auto other = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, 0x52)).value();
  const relay::RelayHostKeys keys{TypedSigningPublicKey(other.public_key).value(),
                                  *relay::LoadOrCreateRelaySigningKey(node_.relay_dir),
                                  crypto::PeerIdFromMlDsaPublicKey(other.public_key).value()};
  const fs::path file = root_ / "keys" / "other.cert";
  std::ofstream(file) << *relay::SelfCertifyRelay(*key, keys, nullptr, kNow);
  EXPECT_EQ(Run({"install", file.string()}), 1);
  EXPECT_NE(err_.str().find("another node"), std::string::npos) << err_.str();
  EXPECT_FALSE(fs::exists(fs::path(node_.relay_dir) / relay::kRelayCertificateFileName));
}

// `link` (pp-specs contracts/relay/LINK.md): what the owner pastes into the app's "Add a relay", alone on stdout.
TEST_F(RelayOperatorTest, TheLinkNamesThisRelayAndItsAddresses) {
  EXPECT_EQ(Run({"link"}), 1) << "no certificate installed yet";
  ASSERT_EQ(Run({"self-certify", "--operator-key", (root_ / "keys" / "operator.json").string()}), 0) << err_.str();

  node_.advertise_addrs = {"/ip4/203.0.113.7/udp/443/adp/2"};
  ASSERT_EQ(Run({"link"}), 0) << err_.str();
  const std::string printed = out_.str();
  EXPECT_EQ(printed.rfind(kRelayLinkPrefix, 0), 0u) << "the link alone: " << printed;
  auto link = FindRelayLink(printed);
  ASSERT_TRUE(link) << link.error().message;
  EXPECT_EQ(link->peer_id, node_.peer_id);
  EXPECT_EQ(link->relay_id, Installed()->relay_id);
  EXPECT_EQ(link->addrs, std::vector<std::string>{"/ip4/203.0.113.7/udp/443/adp/2/p2p/" + node_.peer_id})
      << "the advertised address, with this relay's PeerId";

  ASSERT_EQ(Run({"link", "--addr", "/ip4/198.51.100.2/udp/4001/adp/2", "--addr", "/ip4/1.1.1.1/udp/1/p2p/QmOther"}), 0);
  link = FindRelayLink(out_.str());
  ASSERT_TRUE(link);
  EXPECT_EQ(link->addrs, std::vector<std::string>{"/ip4/198.51.100.2/udp/4001/adp/2/p2p/" + node_.peer_id})
      << "--addr over the advertised ones; another PeerId's dropped";
  EXPECT_NE(err_.str().find("left out 1"), std::string::npos);

  node_.advertise_addrs.clear();
  ASSERT_EQ(Run({"link"}), 0);
  EXPECT_TRUE(FindRelayLink(out_.str())->addrs.empty());
  EXPECT_NE(err_.str().find("--addr"), std::string::npos) << "says how to add one";
  EXPECT_EQ(Run({"link", "--addr"}), 2) << "--addr needs a value";

  const std::string relay = "QmXsqpSGJBw3c6nzQT4oiftb7ucmEr93tfi3QsjRLPDzjR";
  ASSERT_EQ(Run({"link", "--relay", relay, "--relay", node_.peer_id}), 0) << err_.str();
  link = FindRelayLink(out_.str());
  ASSERT_TRUE(link);
  EXPECT_EQ(link->relays, std::vector<std::string>{relay}) << "its own PeerId is no relay";
  EXPECT_NE(err_.str().find("left out 1 relay"), std::string::npos);
  EXPECT_EQ(err_.str().find("--addr"), std::string::npos) << "reached through its relay: no address asked";
}

TEST_F(RelayOperatorTest, UsageErrorsAreExitTwo) {
  EXPECT_EQ(Run({}), 2);
  EXPECT_EQ(Run({"sign-everything"}), 2);
  EXPECT_EQ(Run({"self-certify"}), 2);
  EXPECT_EQ(Run({"install"}), 2);
  EXPECT_EQ(Run({"request", "--out"}), 2);
}

// NR008: the certificate names the relay's owner, who registers without an invite; a later run keeps it.
TEST_F(RelayOperatorTest, SelfCertifyNamesTheOwnerAndTheNextCertificateKeepsIt) {
  const std::string key = (root_ / "keys" / "operator.json").string();
  EXPECT_EQ(Run({"self-certify", "--operator-key", key, "--owner", "bob"}), 1) << "not an Account ID";
  ASSERT_EQ(Run({"self-certify", "--operator-key", key, "--owner", "account:owner"}), 0) << err_.str();
  EXPECT_NE(out_.str().find("Its owner is account:owner"), std::string::npos) << out_.str();
  EXPECT_EQ(RelayCertificateOwner(*Installed()), "account:owner");
  ASSERT_EQ(Run({"self-certify", "--operator-key", key}), 0) << err_.str();
  EXPECT_EQ(Installed()->body.sequence, 2u);
  EXPECT_EQ(RelayCertificateOwner(*Installed()), "account:owner") << "kept";
}

// pp-specs PROVIDER_RECEIPT.md § Who signs: the relay signs its owner's receipts with the signing key its certificate
// certifies, and nothing with another.
TEST_F(RelayOperatorTest, TheReceiptSignerIsTheCertifiedSigningKeyOnly) {
  ASSERT_EQ(Run({"self-certify", "--operator-key", (root_ / "keys" / "operator.json").string()}), 0) << err_.str();
  const auto certificate = Installed();
  ASSERT_NE(certificate, nullptr);
  const auto sign = relay::RelayReceiptSigner(node_.relay_dir, *certificate);
  ASSERT_TRUE(sign) << sign.error().message;
  ASSERT_TRUE(static_cast<bool>(*sign));
  const core::ByteVector bytes{1, 2, 3};
  const core::TypedRead signature =
      core::ReadTypedBlobB64(crypto::BlobKind::kSignature, SignAsProvider(*sign, bytes).value(), "signature");
  const core::TypedRead key =
      ReadTypedBlob(crypto::BlobKind::kSignaturePublicKey, certificate->body.signing_key, "signing key");
  EXPECT_TRUE(VerifyTyped(key, bytes, signature));

  core::RelayCertificate other = *certificate;
  other.body.signing_key =
      TypedSigningPublicKey(
          MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, 0x53)).value().public_key)
          .value();
  const auto none = relay::RelayReceiptSigner(node_.relay_dir, other);
  ASSERT_TRUE(none);
  EXPECT_FALSE(static_cast<bool>(*none)) << "a key the certificate does not certify signs nothing";
  fs::remove(fs::path(node_.relay_dir) / relay::kRelaySigningSeedFileName);
  const auto missing = relay::RelayReceiptSigner(node_.relay_dir, *certificate);
  ASSERT_TRUE(missing);
  EXPECT_FALSE(static_cast<bool>(*missing)) << "never made at start";
  EXPECT_FALSE(fs::exists(fs::path(node_.relay_dir) / relay::kRelaySigningSeedFileName));
}

// projects/relay-payment step 5: the operator's view of payments, read with the node stopped; no store is made.
TEST_F(RelayOperatorTest, OffersAndPaymentsSayNothingIsKeptWithoutMakingAStore) {
  EXPECT_EQ(Run({"offers"}), 0) << err_.str();
  EXPECT_NE(out_.str().find("no payments kept"), std::string::npos) << out_.str();
  EXPECT_EQ(Run({"payments"}), 0) << err_.str();
  EXPECT_EQ(Run({"payments", "reread", "pp-test-net", "4242", "--from", "1"}), 1);
  EXPECT_FALSE(fs::exists(fs::path(node_.relay_dir) / relay::PaymentStore::kFileName));
  EXPECT_EQ(Run({"payments", "refund"}), 2);
}

TEST_F(RelayOperatorTest, OffersPaymentsAndARereadShowWhatTheStoreKeeps) {
  {
    auto store = std::move(relay::PaymentStore::Open(node_.relay_dir).value());
    // A priced offer as an owner signs it (the store holds what the relay took).
    const auto owner = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, 0x61)).value();
    core::RelayOffer offer;
    offer.provider = AccountIdFromMlDsaPublicKey(owner.public_key).value();
    offer.relay_id = MakeOperatorSet(1, {node_.transport_typed})->Id();
    offer.retention_days = 30;
    offer.max_records = 1000;
    offer.max_bytes = 1 << 20;
    offer.price_minor = 100;
    offer.issued_at = kNow;
    offer.ext = WithRelayPayTo(offer.ext, RelayPayTo{.network_id = "pp-test-net", .account = 4242}).value();
    const auto signed_offer = SignRelayOffer(offer, [&owner](const core::ByteVector& bytes) -> Roe<std::string> {
      return Base64Encode(SignTyped(owner.secret_key, bytes).value());
    });
    ASSERT_TRUE(signed_offer) << signed_offer.error().message;
    ASSERT_TRUE(store->PutOffer(relay::HeldOffer{
        .who = 1, .issued_at_ms = kNow, .record = ::pp::common::DumpJson(core::RelayOfferToJson(*signed_offer))}));
    ASSERT_TRUE(store->PutQuote(relay::PaymentQuote{.reference = "pp-pay/1:AAAAAAAAAAAAAAAAAAAAAA",
                                                    .account_id = "account:alice",
                                                    .network = "pp-test-net",
                                                    .pay_to = 4242,
                                                    .amount = 300,
                                                    .periods = 3,
                                                    .offer_issued_at_ms = kNow,
                                                    .created_ms = kNow,
                                                    .expires_at_ms = kNow + 60 * 60 * 1000},
                                relay::PaymentCursor{.next_height = 7, .last_hash = "h"}));
  }
  ASSERT_EQ(Run({"offers"}), 0) << err_.str();
  EXPECT_NE(out_.str().find(
                "friends: issued 2026-12-02T00:00:00Z; 0.0001 PP tokens a month, paid to account 4242 on pp-test-net"),
            std::string::npos)
      << out_.str();
  EXPECT_NE(out_.str().find("30 days, 1000 records"), std::string::npos) << out_.str();

  ASSERT_EQ(Run({"payments"}), 0) << err_.str();
  EXPECT_NE(
      out_.str().find("account:alice: 3 period(s), 0 of 0.0003 PP tokens to account 4242 on pp-test-net; pending until "
                      "2026-12-02T01:00:00Z"),
      std::string::npos)
      << out_.str();
  EXPECT_NE(out_.str().find("account 4242 on pp-test-net from block 7"), std::string::npos) << out_.str();
  ASSERT_EQ(Run({"payments", "--account", "account:bob"}), 0) << err_.str();
  EXPECT_EQ(out_.str().find("alice"), std::string::npos) << out_.str();

  EXPECT_EQ(Run({"payments", "reread", "pp-test-net", "4242"}), 2) << "--from is needed";
  EXPECT_EQ(Run({"payments", "reread", "pp-test-net", "999", "--from", "3"}), 1) << "no cursor for that account";
  ASSERT_EQ(Run({"payments", "reread", "pp-test-net", "4242", "--from", "3"}), 0) << err_.str();
  EXPECT_NE(out_.str().find("reading from block 3 (was 7)"), std::string::npos) << out_.str();
  auto store = std::move(relay::PaymentStore::Open(node_.relay_dir).value());
  const auto cursor = store->Cursor({"pp-test-net", 4242}).value();
  ASSERT_TRUE(cursor);
  EXPECT_EQ(cursor->next_height, 3u);
  EXPECT_TRUE(cursor->last_hash.empty());
}

namespace {

relay::Registration Member(const std::string& account, const int64_t registered_at) {
  relay::Registration r;
  r.account_id = account;
  r.registration_id = "r-" + account;
  r.nickname = "n";
  r.registered_at_ms = registered_at;
  r.admitted_at_ms = registered_at;
  r.expires_at_ms = kNow + 24LL * 60 * 60 * 1000;
  return r;
}

} // namespace

// projects/node-relay NR008: since when the owner owns the relay, by the relay's clock; no file keeps the members.
TEST_F(RelayOperatorTest, TheOwnerSinceIsKeptAndAnotherOwnerStartsAtNow) {
  EXPECT_TRUE(relay::KeptRelayOwnerSince(node_.relay_dir, "account:a").value().same_owner) << "no file";
  EXPECT_EQ(relay::KeptRelayOwnerSince(node_.relay_dir, "account:a").value().since_ms, 0);
  EXPECT_EQ(relay::RelayOwnerSince(node_.relay_dir, "account:a", kNow).value(), 0) << "an upgrade keeps its members";
  EXPECT_EQ(relay::RelayOwnerSince(node_.relay_dir, "account:a", kNow + 5).value(), 0) << "kept";
  EXPECT_FALSE(relay::KeptRelayOwnerSince(node_.relay_dir, "account:b").value().same_owner);
  EXPECT_EQ(relay::RelayOwnerSince(node_.relay_dir, "account:b", kNow + 7).value(), kNow + 7) << "a new owner";
  EXPECT_EQ(relay::KeptRelayOwnerSince(node_.relay_dir, "account:b").value().since_ms, kNow + 7);
  EXPECT_EQ(relay::RelayOwnerSince(node_.relay_dir, "account:a", kNow + 9).value(), kNow + 9) << "and back: new again";
}

// A file there that can't be read is not an owner change: the relay refuses to start, and the file stays for the
// operator to repair or delete.
TEST_F(RelayOperatorTest, AnUnreadableOwnerSinceRefusesAndIsKept) {
  const fs::path path = fs::path(node_.relay_dir) / relay::kRelayOwnerSinceFileName;
  for (const std::string text :
       {"{\"account_id\": \"account:a\", \"since", "[1, 2]", "{\"account_id\": \"account:a\"}", "{\"since_ms\": 5}"}) {
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
    const auto since = relay::RelayOwnerSince(node_.relay_dir, "account:a", kNow);
    ASSERT_FALSE(since) << text;
    EXPECT_NE(since.error().message.find(relay::kRelayOwnerSinceFileName), std::string::npos) << since.error().message;
    EXPECT_FALSE(relay::RelayOwnerSince(node_.relay_dir, "account:b", kNow)) << "nor read as another owner: " << text;
    EXPECT_EQ(ReadAll(path), text) << "kept as it was";
  }
}

// The remove carries no owner stamp, so it records the owner's own: the issued_at of the invite that admitted the
// account, which ends that invite and every older one. A later revoke held already stays; a registration with no
// admitting time (schema 1) has none recorded, and is still collect-only.
TEST_F(RelayOperatorTest, RemoveRecordsTheAdmittingInvitesTime) {
  ASSERT_EQ(
      Run({"self-certify", "--operator-key", (root_ / "keys" / "operator.json").string(), "--owner", "account:owner"}),
      0)
      << err_.str();
  {
    auto opened = relay::RegistrationStore::Open(node_.relay_dir, node_.clock);
    ASSERT_TRUE(opened) << opened.error().message;
    auto& store = *opened;
    ASSERT_TRUE(store->PutRegistration(Member("account:friend", kNow - 5000)));
    ASSERT_TRUE(store->PutRegistration(Member("account:held", kNow - 5000)));
    ASSERT_TRUE(store->PutRevocation("account:held", kNow - 10)); // a revoke the owner signed since
    relay::Registration old = Member("account:old", kNow - 5000);
    old.admitted_at_ms = 0;
    ASSERT_TRUE(store->PutRegistration(old));
  }
  ASSERT_EQ(Run({"remove", "account:friend"}), 0) << err_.str();
  ASSERT_EQ(Run({"remove", "account:held"}), 0) << err_.str();
  ASSERT_EQ(Run({"remove", "account:old"}), 0) << err_.str();
  auto opened = relay::RegistrationStore::Open(node_.relay_dir, node_.clock);
  ASSERT_TRUE(opened) << opened.error().message;
  auto& store = *opened;
  EXPECT_EQ(store->RevokedAt("account:friend").value(), kNow - 5000) << "its invite's time, not this relay's clock";
  EXPECT_EQ(store->RevokedAt("account:held").value(), kNow - 10) << "a later one held stays";
  EXPECT_EQ(store->RevokedAt("account:old").value(), 0) << "none to record";
  EXPECT_TRUE(store->GetRegistration("account:old").value()->collect_only);
}

TEST_F(RelayOperatorTest, MembersListsEachAccountAndRemoveRevokesOne) {
  ASSERT_EQ(Run({"members"}), 0) << err_.str();
  EXPECT_NE(out_.str().find("no one registered"), std::string::npos) << out_.str();
  ASSERT_EQ(
      Run({"self-certify", "--operator-key", (root_ / "keys" / "operator.json").string(), "--owner", "account:owner"}),
      0)
      << err_.str();
  ASSERT_TRUE(relay::RelayOwnerSince(node_.relay_dir, "account:owner", kNow - 100)); // since 0
  {
    auto opened = relay::RegistrationStore::Open(node_.relay_dir, node_.clock);
    ASSERT_TRUE(opened) << opened.error().message;
    auto& store = *opened;
    ASSERT_TRUE(store->PutRegistration(Member("account:owner", kNow - 50)));
    ASSERT_TRUE(store->PutRegistration(Member("account:friend", kNow - 50)));
    ASSERT_TRUE(store->PutRegistration(Member("account:gone", kNow - 50)));
    ASSERT_TRUE(store->SetCollectOnly("account:gone"));
  }
  ASSERT_EQ(Run({"members"}), 0) << err_.str();
  const std::string listed = out_.str();
  EXPECT_NE(listed.find("account:owner \"n\"\n  registered 2026-12-01T23:59:59Z"), std::string::npos) << listed;
  EXPECT_NE(listed.find("  owner\n"), std::string::npos) << listed;
  EXPECT_NE(
      listed.find("account:friend \"n\"\n  registered 2026-12-01T23:59:59Z, until 2026-12-03T00:00:00Z\n  member\n"),
      std::string::npos)
      << listed;
  EXPECT_NE(listed.find("account:gone \"n\"\n  registered 2026-12-01T23:59:59Z, until 2026-12-03T00:00:00Z\n  revoked"),
            std::string::npos)
      << listed;

  EXPECT_EQ(Run({"remove"}), 2);
  EXPECT_EQ(Run({"remove", "account:owner"}), 1) << "the owner is replaced by a certificate, not removed";
  EXPECT_EQ(Run({"remove", "account:stranger"}), 1) << "no registration";
  ASSERT_EQ(Run({"remove", "account:friend"}), 0) << err_.str();
  {
    auto opened = relay::RegistrationStore::Open(node_.relay_dir, node_.clock);
    ASSERT_TRUE(opened) << opened.error().message;
    auto& store = *opened;
    EXPECT_TRUE(store->GetRegistration("account:friend").value()->collect_only) << "collects only";
    EXPECT_EQ(store->RevokedAt("account:friend").value(), kNow - 50)
        << "the issued_at of the invite that admitted it, not this relay's clock";
  }
  ASSERT_EQ(Run({"members"}), 0);
  EXPECT_NE(
      out_.str().find("account:friend \"n\"\n  registered 2026-12-01T23:59:59Z, until 2026-12-03T00:00:00Z\n  revoked"),
      std::string::npos)
      << out_.str();

  // Another owner: every member it didn't admit needs its invite.
  ASSERT_TRUE(relay::RelayOwnerSince(node_.relay_dir, "account:other", kNow));
  {
    auto opened = relay::RegistrationStore::Open(node_.relay_dir, node_.clock);
    ASSERT_TRUE(opened) << opened.error().message;
    auto& store = *opened;
    ASSERT_TRUE(store->PutRegistration(Member("account:new", kNow - 50)));
  }
  ASSERT_EQ(Run({"members"}), 0);
  EXPECT_NE(out_.str().find("account:new \"n\"\n  registered 2026-12-01T23:59:59Z, until 2026-12-03T00:00:00Z\n  "
                            "admitted under another owner"),
            std::string::npos)
      << out_.str();
}
