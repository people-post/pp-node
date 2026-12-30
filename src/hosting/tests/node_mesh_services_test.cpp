#include "node/hosting/NodeMeshServices.h"

#include "core/crypto/CryptoConstants.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/KemKeyBinding.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/SignedBytes.h"
#include "core/crypto/TypedBlob.h"
#include "mesh/discovery/MeshNodeHitCodec.h"
#include "mesh/l4/media_relay/client/MediaRelayClientCoordinator.h"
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

    host.Stop();
  }
  std::filesystem::remove_all(dir);
}

// The org seed's DHT takes the reach record it is given (NodeDhtReach, pp-cpp-mesh docs/DHT.md § 4.2), and a query
// peer is never held down by it: B, A's only query peer, is asked by A's lookup even while the record holds it down
// and calls it gone, as with no record at all. In A's own outage the query peers are what bring it back.
TEST(NodeMeshServicesTest, TheOrgSeedsDhtStillAsksAQueryPeerTheReachRecordHoldsDown) {
  const std::filesystem::path dir = std::filesystem::temp_directory_path() /
                                    ("pp_node_hosting_held_down_test_" + std::to_string(std::random_device{}()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  EnsureSodiumInit();
  {
    IdentityStore identity(dir.string(), "node");
    ASSERT_TRUE(identity.SetDek(ByteVector(kDataEncryptionKeySize, 7)));
    ASSERT_TRUE(identity.LoadOrCreate());
    // Whether B, A's only query peer, was asked by A's lookup for it, with the reach record `wired` (or none) holding
    // B down and gone.
    const auto asked = [&](const bool wired) -> std::optional<bool> {
      auto harness = mesh::test::AmpMeshHarness::Create();
      if (!harness) {
        return std::nullopt;
      }
      auto& h = **harness;
      MetricsRegistry metrics;
      mesh::MeshHost a{mesh::MeshExecutors{}, metrics};
      mesh::MeshHost b{mesh::MeshExecutors{}, metrics};
      if (!mesh::test::AttachAmpStack(a, std::move(h.stack_a), h.ma_a) ||
          !mesh::test::AttachAmpStack(b, std::move(h.stack_b), h.ma_b)) {
        return std::nullopt;
      }
      ConfigureNodeAmpDht(b, identity, AllCapabilities(), /*node_role=*/true, std::vector<std::string>{});
      if (!a.RegisterEndpoint(h.peer_id_b, h.ma_b).isOk()) {
        return std::nullopt;
      }
      const std::string peer_b = h.peer_id_b;
      NodeDhtReach reach;
      if (wired) {
        reach.facts = [peer_b](const std::string& peer_id) {
          mesh::PeerReachFacts facts;
          if (peer_id == peer_b) {
            const int64_t now = mesh::PeerReachRecord::NowMs();
            facts.state = mesh::PeerReachState::Down;
            facts.fails_in_row = 2;
            facts.down_since_ms = now - 2 * 60 * 1000;
            facts.last_fail_ms = now - 1000;
            facts.retry_at_ms = now + 30 * 60 * 1000;
          }
          return facts;
        };
      }
      StartOrgSeedServices(a, identity, AllCapabilities(), /*node_role=*/true, "9.9.9",
                           std::vector<std::string>{peer_b}, {}, std::move(reach));
      auto done = std::make_shared<std::optional<mesh::MeshHost::PeerRecordRoe>>();
      a.FindPeerRecord(peer_b, [done](mesh::MeshHost::PeerRecordRoe found) { *done = std::move(found); });
      for (int i = 0; i < 3000 && !done->has_value(); ++i) {
        a.Tick();
        b.Tick();
        h.clock->Advance(10);
      }
      auto status = TryParseObject(b.DhtOpsStatusJson());
      a.Stop();
      b.Stop();
      if (!done->has_value() || !status) {
        return std::nullopt; // the lookup never ended, or B's DHT is not up
      }
      return status->getNonNegInt("inbound_find_peer").value_or(0) > 0;
    };

    EXPECT_EQ(asked(/*wired=*/false), std::optional<bool>(true)) << "no record: B is asked";
    EXPECT_EQ(asked(/*wired=*/true), std::optional<bool>(true))
        << "held down and gone, B is still asked: a query peer is never held down";
  }
  std::filesystem::remove_all(dir);
}

// The directory's query peers (pp-cpp-mesh v16): unset is the mesh's own, kept current; set is exactly that list, and
// an empty one asks nobody. A braced `{}` argument, as an app passes for "the mesh's own", is unset: it must not turn
// into "ask nobody" now that an empty list means that.
TEST(NodeMeshServicesTest, AnUnsetQueryListIsTheMeshsOwnAndAnEmptyOneAsksNobody) {
  auto harness = mesh::test::AmpMeshHarness::Create();
  ASSERT_TRUE(static_cast<bool>(harness));
  auto& h = **harness;
  MetricsRegistry metrics;
  mesh::MeshHost a{mesh::MeshExecutors{}, metrics};
  mesh::MeshHost b{mesh::MeshExecutors{}, metrics};
  ASSERT_TRUE(static_cast<bool>(mesh::test::AttachAmpStack(a, std::move(h.stack_a), h.ma_a)));
  ASSERT_TRUE(static_cast<bool>(mesh::test::AttachAmpStack(b, std::move(h.stack_b), h.ma_b)));

  // B serves the directory: its own row only.
  ConfigureNodeAmpDirectory(b, /*node_role=*/true, std::nullopt);
  mesh::MeshOwnRow own;
  own.account_id = "account:node-b";
  b.SetOwnDirectoryRow(own);

  // The mesh's own query peers for A: B, as a host's first one.
  ASSERT_TRUE(a.RegisterEndpoint(h.peer_id_b, h.ma_b).isOk());
  const mesh::MeshRegistration provider = a.AddQueryPeers({h.peer_id_b}, mesh::MeshQueryPeerRank::BeforeDerived);
  ASSERT_EQ(a.DirectoryQueryPeerKeys(), std::vector<std::string>{h.peer_id_b});

  const auto list = [&]() -> std::optional<mesh::MeshHost::DirectoryNodesRoe> {
    auto listed = std::make_shared<std::optional<mesh::MeshHost::DirectoryNodesRoe>>();
    a.ListDirectoryNodes([listed](mesh::MeshHost::DirectoryNodesRoe r) { *listed = std::move(r); });
    for (int i = 0; i < 2000 && !listed->has_value(); ++i) {
      a.Tick();
      b.Tick();
      h.clock->Advance(10);
    }
    return *listed;
  };
  const auto lists_b = [](const std::optional<mesh::MeshHost::DirectoryNodesRoe>& listed) {
    return listed && *listed && (*listed)->size() == 1 && (*listed)->front().account_id == "account:node-b";
  };

  ConfigureNodeAmpDirectory(a, /*node_role=*/false, {});
  auto listed = list();
  EXPECT_TRUE(lists_b(listed)) << "a braced {} is unset: the mesh's own, B";

  ConfigureNodeAmpDirectory(a, /*node_role=*/false, std::vector<std::string>{});
  listed = list();
  ASSERT_TRUE(listed.has_value()) << "answered";
  ASSERT_FALSE(*listed) << "an empty list asks nobody";
  EXPECT_NE((*listed).error().message.find("no directory query peers"), std::string::npos) << (*listed).error().message;

  ConfigureNodeAmpDirectory(a, /*node_role=*/false, std::vector<std::string>{h.peer_id_b});
  EXPECT_TRUE(lists_b(list())) << "exactly the list given";

  a.Stop();
  b.Stop();
}

// Walking for askers (pp-cpp-mesh docs/DHT.md § 8.2): the library call with nothing set does not help (the product's
// loader chooses its own default); asked to, a node helps only when it takes part in the DHT.
TEST(NodeMeshServicesTest, ANodeHelpsAskersOnlyWhenToldAndTakingPart) {
  const std::filesystem::path dir = std::filesystem::temp_directory_path() /
                                    ("pp_node_hosting_dht_help_test_" + std::to_string(std::random_device{}()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  {
    IdentityStore identity(dir.string(), "node");
    const auto helps = [&](const MeshConfig& config, const bool node_role, NodeDhtHelp help) -> std::optional<bool> {
      auto harness = mesh::test::AmpMeshHarness::Create();
      if (!harness) {
        return std::nullopt;
      }
      MetricsRegistry metrics;
      mesh::MeshHost host{mesh::MeshExecutors{}, metrics};
      if (!mesh::test::AttachAmpStack(host, std::move((*harness)->stack_b), (*harness)->ma_b)) {
        return std::nullopt;
      }
      ConfigureNodeAmpDht(host, identity, config, node_role, std::nullopt, {}, std::move(help));
      auto status = TryParseObject(host.DhtOpsStatusJson());
      host.Stop();
      if (!status || !status->contains("inbound_store")) {
        return std::nullopt; // no DHT status: the host did not take the configuration
      }
      return status->getObject("help") != nullptr; // the help counts show while the node helps
    };

    EXPECT_EQ(helps(AllCapabilities(), /*node_role=*/true, {}), std::optional<bool>(false)) << "nothing set: no help";
    EXPECT_EQ(helps(AllCapabilities(), /*node_role=*/true, NodeDhtHelp{.help = true}), std::optional<bool>(true));
    MeshConfig no_dht = AllCapabilities();
    no_dht.capabilities.dht = false;
    EXPECT_EQ(helps(no_dht, /*node_role=*/true, NodeDhtHelp{.help = true}), std::optional<bool>(false))
        << "a node that does not take part does not help";
    EXPECT_EQ(helps(AllCapabilities(), /*node_role=*/false, NodeDhtHelp{.help = true}), std::optional<bool>(false))
        << "nor does a client";
  }
  std::filesystem::remove_all(dir);
}

// The known askers are a set replaced whole: an asker in it is known, any other a stranger.
TEST(NodeMeshServicesTest, KnownAskersAreTheLastSetGiven) {
  NodeKnownAskers known;
  EXPECT_EQ(known.Priority("QmA"), mesh::DhtHelpPriority::Stranger) << "empty at first";
  known.Set({"QmA", "QmB", "QmA"});
  EXPECT_EQ(known.Count(), 2u);
  EXPECT_EQ(known.Priority("QmA"), mesh::DhtHelpPriority::Known);
  EXPECT_EQ(known.Priority("QmC"), mesh::DhtHelpPriority::Stranger);
  known.Set({"QmC"});
  EXPECT_EQ(known.Priority("QmA"), mesh::DhtHelpPriority::Stranger) << "replaced, not added to";
  EXPECT_EQ(known.Priority("QmC"), mesh::DhtHelpPriority::Known);
}

// `mesh.media_relay_strangers` takes its two words only: anything else is refused by the caller, never read as one.
TEST(NodeMeshServicesTest, MediaRelayStrangersIsNeverOrAlways) {
  EXPECT_EQ(ParseMediaRelayStrangers("always"), std::optional(mesh::RelayStrangers::Always));
  EXPECT_EQ(ParseMediaRelayStrangers("never"), std::optional(mesh::RelayStrangers::Never));
  for (const char* other : {"", "Never", "ALWAYS", "unless_unreachable", "no", "false", " never", "never "}) {
    EXPECT_EQ(ParseMediaRelayStrangers(other), std::nullopt) << "'" << other << "'";
  }
}

// Under `never` the members are a set replaced whole when a read gives another one; a failed read keeps the set in
// place (never emptied, never opened to strangers), and the relay takes no new work until a first set is in place.
// Under `always` there is nothing to push.
TEST(NodeMeshServicesTest, TheMediaRelaysMembersAreTheLastSetRead) {
  NodeMediaRelayMembers always;
  EXPECT_TRUE(always.Ready());
  EXPECT_FALSE(always.Next(std::vector<std::string>{"QmA"}).has_value()) << "always: strangers served, nothing pushed";
  EXPECT_FALSE(always.Count().has_value());

  NodeMediaRelayMembers members(mesh::RelayStrangers::Never);
  EXPECT_FALSE(members.Ready()) << "no set yet: no new work";
  EXPECT_FALSE(members.Next(std::nullopt).has_value()) << "a failed first read: still none";
  EXPECT_FALSE(members.Ready());

  auto first = members.Next(std::vector<std::string>{"QmA", "QmB", "QmA"});
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(first->strangers, std::optional(mesh::RelayStrangers::Never));
  EXPECT_EQ(first->contact_peer_ids, (std::unordered_set<std::string>{"QmA", "QmB"}));
  EXPECT_FALSE(members.Ready()) << "ready once the mesh took it";
  members.Pushed(*first);
  EXPECT_TRUE(members.Ready());
  EXPECT_EQ(members.Count(), std::optional<size_t>(2));

  EXPECT_FALSE(members.Next(std::vector<std::string>{"QmB", "QmA"}).has_value()) << "the same set: nothing to push";
  EXPECT_FALSE(members.Next(std::nullopt).has_value()) << "a failed read keeps the set in place";

  auto removed = members.Next(std::vector<std::string>{"QmB"});
  ASSERT_TRUE(removed.has_value()) << "a member removed: pushed";
  EXPECT_EQ(removed->contact_peer_ids, (std::unordered_set<std::string>{"QmB"}));
  members.Pushed(*removed);

  auto none = members.Next(std::vector<std::string>{});
  ASSERT_TRUE(none.has_value()) << "the last member gone: an empty set read is pushed, not kept";
  EXPECT_TRUE(none->contact_peer_ids.empty());
  EXPECT_EQ(none->strangers, std::optional(mesh::RelayStrangers::Never)) << "still never: empty is nobody, not all";
  members.Pushed(*none);
  EXPECT_TRUE(members.Ready());
  EXPECT_EQ(members.Count(), std::optional<size_t>(0));
}

namespace {

/**
 * A device (A, a bare Amp stack) asking the org seed (B, a mesh host on the other stack) for a media relay quote, as a
 * call does. B is started as pp-node starts it: StartOrgSeedServices with `strangers`, after Start left its media relay
 * serving.
 */
class MediaRelayQuoteRig {
public:
  explicit MediaRelayQuoteRig(const mesh::RelayStrangers strangers) : dir_(TempDir()) {
    EnsureSodiumInit();
    std::filesystem::create_directories(dir_);
    identity_ = std::make_unique<IdentityStore>(dir_.string(), "node");
    auto harness = mesh::test::AmpMeshHarness::Create();
    if (!harness || !identity_->SetDek(ByteVector(kDataEncryptionKeySize, 7)) || !identity_->LoadOrCreate()) {
      return;
    }
    h_ = std::move(*harness);
    b_ = std::make_unique<mesh::MeshHost>(mesh::MeshExecutors{}, metrics_);
    if (!mesh::test::AttachAmpStack(*b_, std::move(h_->stack_b), h_->ma_b) ||
        !h_->runtime_a->RegisterEndpoint(h_->peer_id_b, h_->ma_b).isOk()) {
      return;
    }
    (void)b_->SetMediaRelayServeInbound(true); // as Start leaves a node that hosts the media relay
    StartOrgSeedServices(*b_, *identity_, AllCapabilities(), /*node_role=*/true, "9.9.9", std::vector<std::string>{},
                         {}, {}, strangers);
    client_ = std::make_unique<mesh::MediaRelayClientCoordinator>(*h_->runtime_a);
    client_->Start();
    ready_ = true;
  }

  ~MediaRelayQuoteRig() {
    if (client_) {
      client_->Stop();
    }
    client_.reset();
    if (b_) {
      b_->Stop();
    }
    b_.reset();
    h_.reset();
    identity_.reset();
    std::filesystem::remove_all(dir_);
  }

  bool Ready() const { return ready_; }
  mesh::MeshHost& B() { return *b_; }
  const std::string& DeviceA() const { return h_->peer_id_a; }

  /** Whether B quotes A a session: none when no answer came. */
  std::optional<bool> Quoted() {
    auto done = std::make_shared<std::optional<bool>>();
    mesh::MediaRelayQuoteRequest request;
    request.session_id = "call-" + std::to_string(++calls_);
    request.participants = 2;
    (void)client_->StartQuote(h_->peer_id_b, request,
                              [done](mesh::MediaRelayRoe<mesh::MediaRelayQuote> quote) { *done = quote && quote->ok; });
    for (int i = 0; i < 3000 && !done->has_value(); ++i) {
      b_->Tick();
      if (h_->stack_a) {
        h_->stack_a->Pump();
        h_->stack_a->Tick();
      }
      h_->clock->Advance(10);
    }
    return *done;
  }

private:
  static std::filesystem::path TempDir() {
    return std::filesystem::temp_directory_path() /
           ("pp_node_hosting_media_members_test_" + std::to_string(std::random_device{}()));
  }

  std::filesystem::path dir_;
  MetricsRegistry metrics_;
  std::unique_ptr<IdentityStore> identity_;
  std::unique_ptr<mesh::test::AmpMeshHarness> h_;
  std::unique_ptr<mesh::MeshHost> b_;
  std::unique_ptr<mesh::MediaRelayClientCoordinator> client_;
  bool ready_ = false;
  int calls_ = 0;
};

} // namespace

// Unset (`always`), the org seed's media relay quotes a stranger, as it always has.
TEST(NodeMeshServicesTest, AnOrgSeedsMediaRelayQuotesAStrangerUnderAlways) {
  MediaRelayQuoteRig rig(mesh::RelayStrangers::Always);
  ASSERT_TRUE(rig.Ready());
  EXPECT_TRUE(rig.B().Serving().media_relay);
  EXPECT_EQ(rig.Quoted(), std::optional<bool>(true));
}

// Under `never`: no new work from the start until the members are in place (not the mesh's default, which serves all);
// then a member's device is quoted and a stranger is not; a failed read keeps the member; a member removed is refused.
TEST(NodeMeshServicesTest, UnderNeverTheMediaRelayQuotesMembersOnly) {
  MediaRelayQuoteRig rig(mesh::RelayStrangers::Never);
  ASSERT_TRUE(rig.Ready());
  EXPECT_FALSE(rig.B().Serving().media_relay) << "no new work before the first set";
  EXPECT_EQ(rig.Quoted(), std::optional<bool>(false)) << "nobody quoted before the first set";

  NodeMediaRelayMembers members(mesh::RelayStrangers::Never);
  EXPECT_TRUE(PushMediaRelayMembers(rig.B(), members, std::vector<std::string>{"QmSomeoneElse"}))
      << "the first set in place: the caller turns serving on";
  ASSERT_TRUE(rig.B().SetMediaRelayServeInbound(true));
  EXPECT_EQ(rig.Quoted(), std::optional<bool>(false)) << "a stranger is refused";

  EXPECT_FALSE(PushMediaRelayMembers(rig.B(), members, std::vector<std::string>{"QmSomeoneElse", rig.DeviceA()}))
      << "already ready";
  EXPECT_EQ(rig.Quoted(), std::optional<bool>(true)) << "a member's device is quoted";

  EXPECT_FALSE(PushMediaRelayMembers(rig.B(), members, std::nullopt));
  EXPECT_EQ(rig.Quoted(), std::optional<bool>(true)) << "a failed read keeps the member";

  EXPECT_FALSE(PushMediaRelayMembers(rig.B(), members, std::vector<std::string>{"QmSomeoneElse"}));
  EXPECT_EQ(rig.Quoted(), std::optional<bool>(false)) << "a member removed is refused from the next quote";

  EXPECT_FALSE(PushMediaRelayMembers(rig.B(), members, std::vector<std::string>{}));
  EXPECT_EQ(rig.Quoted(), std::optional<bool>(false)) << "no members: nobody, never everyone";
}
