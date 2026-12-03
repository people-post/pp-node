#include "node/relay/RelayIdentity.h"

#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/TypedBlob.h"

#include "crypto/PeerId.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "node/Names.h"

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

using namespace pp::node;

namespace {

constexpr int64_t kNow = 1796169600000; // 2026-12-02

struct Key {
  core::MlDsaKeyPair pair;
  core::ByteVector typed;
};

Key Seeded(const uint8_t seed) {
  Key key;
  key.pair = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, seed)).value();
  key.typed = TypedSigningPublicKey(key.pair.public_key).value();
  return key;
}

/** A person's relay at home: a 1-of-1 operator set certifying `transport`. */
std::string Certificate(const Key& transport, const uint8_t bindings, std::vector<std::string> origins = {}) {
  static const Key op = Seeded(0x41);
  static const Key signing = Seeded(0x61);
  RelayCertificateBody body;
  body.version = kRelayCertificateVersion2;
  body.founding = MakeOperatorSet(1, {op.typed}).value();
  body.sequence = 1;
  body.issued_at = kNow - 1000;
  body.origins = std::move(origins);
  body.transport_key = transport.typed;
  body.signing_key = signing.typed;
  body.bindings = bindings;
  return Base64Encode(
      SignRelayCertificate(body, {OperatorSigner{.signer_index = 0, .secret_key = op.pair.secret_key}}).value());
}

std::string PeerIdOf(const Key& key) {
  return crypto::PeerIdFromMlDsaPublicKey(key.pair.public_key).value();
}

class RelayIdentityTest : public ::testing::Test {
protected:
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  std::string Write(const std::string& text) {
    std::filesystem::create_directories(dir_);
    const auto path = dir_ / "relay.cert";
    std::ofstream(path) << text;
    return path.string();
  }
  std::filesystem::path dir_ =
      std::filesystem::temp_directory_path() /
      ("pp-relay-identity-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
};

} // namespace

// projects/node-relay NR005: a relay at home proves who it is with a version 2 certificate of its own node's key.
TEST_F(RelayIdentityTest, AVersionTwoCertificateOfThisNodeIsServed) {
  const Key node = Seeded(0x51);
  const std::string b64 = Certificate(node, kRelayBindingAmp);
  auto certificate = relay::LoadRelayCertificate(Write(b64 + "\n"), PeerIdOf(node), kNow);
  ASSERT_TRUE(certificate) << certificate.error().message;
  EXPECT_EQ((*certificate)->audience_peer_id, PeerIdOf(node));

  const relay::RelayAnswer answer = relay::RelayIdentityAnswer(certificate->get());
  EXPECT_EQ(answer.status, 200);
  EXPECT_EQ(answer.body.getIf<int64_t>("schema_version"), 2);
  EXPECT_EQ(answer.body.getString("relay_id").value_or(""), (*certificate)->relay_id.ToString());
  EXPECT_EQ(answer.body.getString("certificate_b64").value_or(""), b64) << "as written, trailing newline aside";
}

TEST_F(RelayIdentityTest, AnotherNodesCertificateOrOneWithoutAmpIsRefused) {
  const Key node = Seeded(0x51);
  const Key other = Seeded(0x52);
  auto wrong_node = relay::LoadRelayCertificate(Write(Certificate(other, kRelayBindingAmp)), PeerIdOf(node), kNow);
  ASSERT_FALSE(wrong_node);
  EXPECT_NE(wrong_node.error().message.find("another node"), std::string::npos) << wrong_node.error().message;

  auto https_only = relay::LoadRelayCertificate(
      Write(Certificate(node, kRelayBindingHttps, {"https://relay.example/api/relay"})), PeerIdOf(node), kNow);
  ASSERT_FALSE(https_only);
  EXPECT_NE(https_only.error().message.find("Amp binding"), std::string::npos) << https_only.error().message;
}

TEST_F(RelayIdentityTest, AMissingOrGarbledFileIsRefusedSayingWhy) {
  const Key node = Seeded(0x51);
  auto missing = relay::LoadRelayCertificate((dir_ / "none.cert").string(), PeerIdOf(node), kNow);
  ASSERT_FALSE(missing);
  EXPECT_NE(missing.error().message.find("cannot read"), std::string::npos);
  auto garbled = relay::LoadRelayCertificate(Write("not a certificate"), PeerIdOf(node), kNow);
  ASSERT_FALSE(garbled);
  EXPECT_NE(garbled.error().message.find("malformed"), std::string::npos) << garbled.error().message;
}

TEST_F(RelayIdentityTest, WithNoCertificateTheRelayCannotProveWhoItIs) {
  const relay::RelayAnswer answer = relay::RelayIdentityAnswer(nullptr);
  EXPECT_EQ(answer.status, 503);
  EXPECT_EQ(answer.code, "relay_identity_unavailable");
}
