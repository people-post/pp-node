#include "node/hosting/NodeMeshServices.h"

#include "core/crypto/CryptoConstants.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/KemKeyBinding.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/SignedBytes.h"
#include "core/crypto/TypedBlob.h"
#include "mesh/discovery/MeshNodeHitCodec.h"
#include "mesh/testing/host_testing.h"
#include "mesh/testing/mesh_test_harness.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <random>
#include <string>
#include "node/Names.h"

// The deprecated forwarders are still tested for their release (MSVC knows no GCC pragma: C4068, then C4996).
#if defined(_MSC_VER)
#define TESTS_ALLOW_DEPRECATED_BEGIN __pragma(warning(push)) __pragma(warning(disable : 4996))
#define TESTS_ALLOW_DEPRECATED_END __pragma(warning(pop))
#else
#define TESTS_ALLOW_DEPRECATED_BEGIN \
  _Pragma("GCC diagnostic push") _Pragma("GCC diagnostic ignored \"-Wdeprecated-declarations\"")
#define TESTS_ALLOW_DEPRECATED_END _Pragma("GCC diagnostic pop")
#endif
namespace pp::core {}
using namespace ::pp::core;

using namespace pp::node;

namespace {

MeshConfig AllCapabilities() {
  MeshConfig mesh;
  mesh.capabilities.circuit_relay = true;
  mesh.capabilities.media_relay = true;
  mesh.capabilities.dht = true;
  return mesh;
}

} // namespace

// A client role hosts no node services, whatever its capabilities say.
TEST(NodeMeshServicesTest, ClientHostsNothing) {
  mesh::MeshHostConfig cfg;
  ApplyNodeHosting(cfg, AllCapabilities(), /*node_role=*/false);
  EXPECT_FALSE(cfg.services.circuit_relay);
  EXPECT_FALSE(cfg.services.media_relay);
  EXPECT_FALSE(cfg.services.dht);
  EXPECT_FALSE(cfg.services.directory);
}

// A node hosts relays / DHT per capability and always serves the directory twin.
TEST(NodeMeshServicesTest, NodeHostsPerCapabilityAndDirectory) {
  MeshConfig mesh = AllCapabilities();
  mesh.capabilities.media_relay = false;
  mesh::MeshHostConfig cfg;
  ApplyNodeHosting(cfg, mesh, /*node_role=*/true);
  EXPECT_TRUE(cfg.services.circuit_relay);
  EXPECT_FALSE(cfg.services.media_relay);
  EXPECT_TRUE(cfg.services.dht);
  EXPECT_TRUE(cfg.services.directory);

  mesh::MeshHostConfig bare;
  ApplyNodeHosting(bare, MeshConfig{}, /*node_role=*/true);
  EXPECT_TRUE(bare.services.directory);
}

// The operator's limits (mesh.limits, pp-cpp-core v4) reach the mesh host as its overrides; an unset one keeps the
// role's preset. No role is set here: the caller says it (pp-node's NodeBootstrap: ServingNode).
TEST(NodeMeshServicesTest, TheOperatorsLimitsReachTheHost) {
  MeshConfig mesh = AllCapabilities();
  mesh.limits.max_links = 20000;
  mesh.limits.opens = 0;
  mesh.limits.turn_budget = std::chrono::microseconds{5000};
  mesh.limits.unanswered_send_window = std::chrono::milliseconds{30000};
  mesh::MeshHostConfig cfg;
  ApplyNodeHosting(cfg, mesh, /*node_role=*/true);
  EXPECT_EQ(cfg.limits.max_links, std::optional<size_t>(20000));
  EXPECT_EQ(cfg.limits.opens, std::optional<uint32_t>(0)) << "0 turns that budget off";
  EXPECT_EQ(cfg.limits.turn_budget, std::optional<std::chrono::microseconds>(5000));
  EXPECT_EQ(cfg.limits.unanswered_send_window, std::optional<std::chrono::milliseconds>(30000));
  EXPECT_FALSE(cfg.limits.per_source.has_value()) << "unset: the role's preset";
  EXPECT_EQ(cfg.role, mesh::MeshHostConfig{}.role) << "the caller says the role";
}

// The deprecated forwarder (one library release) answers as the mesh derives them (MB001): the directory's nodes that
// list an address to dial them at, then the configured seeds' PeerIds; each once.
// The operator's pricing and budget become the media relay's terms (mesh-node-boundary MB005): the rate (the label
// follows it, the config's mode is not read) and the per-user and per-session bandwidth; 0 or unset keeps the mesh's.
TEST(NodeMeshServicesTest, TheOperatorsPricingAndBudgetBecomeTheRelaysTerms) {
  const mesh::MediaRelayTerms defaults;
  MeshConfig none;
  const mesh::MediaRelayTerms unset = MediaRelayTermsFrom(none);
  EXPECT_EQ(unset.rate, 0.0) << "free unless a rate is set";
  EXPECT_EQ(unset.user_up_bps, defaults.user_up_bps);
  EXPECT_EQ(unset.session_down_bps, defaults.session_down_bps);
  EXPECT_EQ(unset.ceiling_bytes, defaults.ceiling_bytes);

  MeshConfig paid;
  paid.pricing.media_relay.mode = "volunteer"; // a label: the rate decides
  paid.pricing.media_relay.rate = 2.5;
  paid.media_relay_budget.default_per_user_up_bps = 300'000;
  paid.media_relay_budget.default_per_user_down_bps = 1'000'000;
  paid.media_relay_budget.max_session_up_bps = 0; // the default
  paid.media_relay_budget.max_session_down_bps = 6'000'000;
  paid.media_relay_budget.node_capacity_up_bps = 99'000'000; // not a term
  const mesh::MediaRelayTerms terms = MediaRelayTermsFrom(paid);
  EXPECT_EQ(terms.rate, 2.5);
  EXPECT_EQ(terms.user_up_bps, 300'000);
  EXPECT_EQ(terms.user_down_bps, 1'000'000);
  EXPECT_EQ(terms.session_up_bps, defaults.session_up_bps);
  EXPECT_EQ(terms.session_down_bps, 6'000'000);
  EXPECT_EQ(terms.ceiling_bytes, defaults.ceiling_bytes);

  MeshConfig negative;
  negative.pricing.media_relay.rate = -1;
  EXPECT_EQ(MediaRelayTermsFrom(negative).rate, 0.0) << "no negative price";
}

TEST(NodeMeshServicesTest, TheDeprecatedQueryPeersForwardToTheMeshs) {
  const auto adp = [](const std::string& host, const std::string& peer_id) {
    return "/ip4/" + host + "/udp/443/adp/2/p2p/" + peer_id;
  };
  mesh::MeshDirectoryNode a;
  a.peer_id = "QmDirA";
  a.multiaddrs = {adp("9.9.9.9", "QmDirA")};
  mesh::MeshDirectoryNode dup;
  dup.peer_id = "QmSeed1";
  dup.multiaddrs = {adp("9.9.9.8", "QmSeed1")};
  mesh::MeshDirectoryNode unreachable; // nothing to dial it at: not asked
  unreachable.peer_id = "QmDirB";
  mesh::MeshDirectoryNode empty;
  const std::vector<std::string> seeds = {adp("1.2.3.4", "QmSeed1"), adp("5.6.7.8", "QmSeed2"),
                                          "/ip4/5.6.7.8/udp/443/adp/2"};
  TESTS_ALLOW_DEPRECATED_BEGIN
  EXPECT_EQ(CollectNodeQueryPeerKeys(seeds, {a, dup, unreachable, empty}),
            (std::vector<std::string>{"QmDirA", "QmSeed1", "QmSeed2"}));
  EXPECT_EQ(CollectNodeQueryPeerKeys(seeds), (std::vector<std::string>{"QmSeed1", "QmSeed2"}));
  TESTS_ALLOW_DEPRECATED_END
}

// The node's row carries its account's keys as a key card does (mesh v10, docs/DIRECTORY.md): typed keys and a KEM
// binding v2 the account signed, so the mesh keeps all three and a reader can check them.
TEST(NodeMeshServicesTest, RowKeysAreTheAccountsTypedWithABindingV2) {
  const std::filesystem::path dir = std::filesystem::temp_directory_path() /
                                    ("pp_node_hosting_row_keys_test_" + std::to_string(std::random_device{}()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  EnsureSodiumInit();
  {
    IdentityStore identity(dir.string(), "node");
    ASSERT_TRUE(identity.SetDek(ByteVector(kDataEncryptionKeySize, 7)));
    ASSERT_TRUE(identity.LoadOrCreate());
    const LocalIdentity local = identity.Get().value();

    auto keys = LocalDirectoryRowKeys(identity);
    ASSERT_TRUE(keys) << keys.error().message;
    EXPECT_EQ(mesh::SigningPublicKeyShape(keys->signing_public_key_b64), mesh::DirectoryKeyShape::Ok);
    EXPECT_EQ(mesh::KemPublicKeyShape(keys->kem_public_key_b64), mesh::DirectoryKeyShape::Ok);
    EXPECT_EQ(mesh::KemBindingShape(keys->kem_binding_b64), mesh::DirectoryKeyShape::Ok);

    // The account's keys (not the device's): the signing key hashes to the row's Account ID.
    const TypedRead signing =
        ReadTypedBlobB64(pp::crypto::BlobKind::kSignaturePublicKey, keys->signing_public_key_b64, "key");
    const TypedRead kem = ReadTypedBlobB64(pp::crypto::BlobKind::kKemPublicKey, keys->kem_public_key_b64, "kem");
    ASSERT_TRUE(signing.ok() && kem.ok());
    EXPECT_EQ(AccountIdFromMlDsaPublicKey(signing.raw).value(), local.account_id);
    EXPECT_EQ(Base64Encode(signing.raw), local.account_signing_public_key_b64);
    EXPECT_EQ(Base64Encode(kem.raw), local.kem_public_key_b64);

    // u8 2 ‖ ext area (empty) ‖ LenBytes(typed signature), the signature the account's over the v2 signed bytes.
    const ByteVector blob = Base64Decode(keys->kem_binding_b64).value();
    SignedBlobReader in(blob);
    EXPECT_EQ(in.U8(), kKemBindingVersion);
    EXPECT_TRUE(in.Ext().empty());
    const ByteVector signature_blob = in.Bytes();
    ASSERT_TRUE(in.Done());
    const TypedRead signature = ReadTypedBlob(pp::crypto::BlobKind::kSignature, signature_blob, "binding signature");
    ASSERT_TRUE(signature.ok());
    const ByteVector signed_bytes = KemBindingSignBytes(Base64Decode(keys->signing_public_key_b64).value(),
                                                        Base64Decode(keys->kem_public_key_b64).value());
    EXPECT_TRUE(VerifyTyped(signing, signed_bytes, signature));
    EXPECT_TRUE(VerifyKemBinding(local.account_id, keys->signing_public_key_b64, keys->kem_public_key_b64,
                                 keys->kem_binding_b64))
        << "the key card's check (KemKeyBinding v2) takes it";

    // Through the mesh's row codec: kept, nothing flagged.
    mesh::MeshNodeHit hit;
    hit.account_id = local.account_id;
    hit.signing_public_key_b64 = keys->signing_public_key_b64;
    hit.kem_public_key_b64 = keys->kem_public_key_b64;
    hit.kem_binding_b64 = keys->kem_binding_b64;
    auto back = mesh::MeshNodeHitFromObject(mesh::MeshNodeHitToObject(hit));
    ASSERT_TRUE(back);
    EXPECT_EQ(back->kem_binding_b64, keys->kem_binding_b64);
    EXPECT_EQ(back->signing_public_key_b64, keys->signing_public_key_b64);
    EXPECT_FALSE(back->keys_update_needed);
  }
  std::filesystem::remove_all(dir);
}

// The org seed's services on a running mesh (MB001, MB002): the mesh serves the node's own row — what LocalMeshOwnRow
// says (its account, keys, services, version) with the mesh's PeerId, addresses and wire.
TEST(NodeMeshServicesTest, TheOrgSeedsRowIsWhatItSaysWithTheMeshsAddresses) {
  const std::filesystem::path dir = std::filesystem::temp_directory_path() /
                                    ("pp_node_hosting_own_row_test_" + std::to_string(std::random_device{}()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  EnsureSodiumInit();
  {
    IdentityStore identity(dir.string(), "node");
    ASSERT_TRUE(identity.SetDek(ByteVector(kDataEncryptionKeySize, 7)));
    ASSERT_TRUE(identity.LoadOrCreate());
    const LocalIdentity local = identity.Get().value();
    MeshConfig config = AllCapabilities();
    config.capabilities.ledger_gateway = true;

    const mesh::MeshOwnRow own = LocalMeshOwnRow(identity, config, "9.9.9");
    EXPECT_EQ(own.account_id, local.account_id);
    EXPECT_EQ(own.node_version, "9.9.9");
    EXPECT_TRUE(own.capabilities.circuit_relay && own.capabilities.media_relay && own.capabilities.dht &&
                own.capabilities.ledger_gateway);
    EXPECT_TRUE(own.signing_public_key_b64 && own.kem_public_key_b64 && own.kem_binding_b64);

    auto harness = mesh::test::AmpMeshHarness::Create();
    ASSERT_TRUE(static_cast<bool>(harness));
    MetricsRegistry metrics;
    mesh::MeshHost host{mesh::MeshExecutors{}, metrics};
    ASSERT_TRUE(static_cast<bool>(mesh::test::AttachAmpStack(host, std::move((*harness)->stack_b), (*harness)->ma_b)));
    StartOrgSeedServices(host, identity, config, /*node_role=*/true, "9.9.9");

    const auto row = host.OwnDirectoryRow();
    ASSERT_TRUE(row.has_value()) << "the mesh serves the node's row";
    EXPECT_EQ(row->entity_kind, "mesh_node");
    EXPECT_EQ(row->account_id, local.account_id);
    EXPECT_EQ(row->node_version, "9.9.9");
    EXPECT_EQ(row->signing_public_key_b64, own.signing_public_key_b64);
    EXPECT_EQ(row->kem_public_key_b64, own.kem_public_key_b64);
    EXPECT_TRUE(row->kem_binding_b64.has_value()) << "a binding the account signed (a fresh signature each time)";
    EXPECT_TRUE(row->capabilities.ledger_gateway);
    EXPECT_EQ(row->amp_wire, mesh::MeshHost::WireVersions().amp_wire);
    ASSERT_EQ(row->endpoints.size(), 1u);
    EXPECT_EQ(row->endpoints[0].peer_id, host.LocalPeerId());
    EXPECT_EQ(row->endpoints[0].multiaddrs, host.AdvertisedAddresses()) << "the mesh's addresses, its one rule";

    // The deprecated BuildLocalMeshNodeHit (one library release) builds the same row the mesh's way, with its config's
    // advertised addresses first, then the host's (which depend on the machine's network), each once.
    const std::string configured = "/ip4/203.0.113.5/udp/443/adp/2/p2p/" + host.LocalPeerId();
    config.advertise_multiaddrs = {configured};
    TESTS_ALLOW_DEPRECATED_BEGIN
    const mesh::MeshNodeHit built = BuildLocalMeshNodeHit(identity, host, config, "9.9.9");
    TESTS_ALLOW_DEPRECATED_END
    EXPECT_EQ(built.account_id, local.account_id);
    EXPECT_EQ(built.amp_wire, row->amp_wire);
    ASSERT_EQ(built.endpoints.size(), 1u);
    EXPECT_EQ(built.endpoints[0].peer_id, host.LocalPeerId());
    const std::vector<std::string>& listed = built.endpoints[0].multiaddrs;
    ASSERT_FALSE(listed.empty());
    EXPECT_EQ(listed.front(), configured);
    const std::vector<std::string> host_addresses = host.AdvertisedAddresses();
    for (size_t i = 1; i < listed.size(); ++i) {
      EXPECT_NE(std::find(host_addresses.begin(), host_addresses.end(), listed[i]), host_addresses.end()) << listed[i];
    }
    host.Stop();
  }
  std::filesystem::remove_all(dir);
}
