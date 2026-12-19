#include "node/relay/RelayService.h"
#include "node/relay/RegistrationStore.h"

#include "common/Utilities.h"

#include "mesh/testing/host_testing.h"
#include "mesh/testing/mesh_test_harness.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <algorithm>
#include <chrono>
#include <filesystem>

#include "node/Names.h"

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

using namespace pp::node;

namespace {

std::filesystem::path FreshDir() {
  return std::filesystem::temp_directory_path() /
         ("pp-relay-service-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
}

} // namespace

// projects/node-services SV007: the relay role is off until its settings enable it (Hongwei, 2026-11-27).
TEST(RelayServiceTest, OffItStartsNothingAndMakesNoFolder) {
  mesh::MeshHost mesh{mesh::MeshExecutors{}, MetricsRegistry::Global()};
  relay::RelayService relay;
  relay::RelayService::Options options;
  options.work_dir = (FreshDir() / "relay").string();
  ASSERT_TRUE(static_cast<bool>(relay.Start(mesh, options)));
  EXPECT_FALSE(relay.Started());
  EXPECT_FALSE(std::filesystem::exists(options.work_dir)) << "no folder, so no dormant data elsewhere";
}

TEST(RelayServiceTest, OnItNeedsAStartedMesh) {
  mesh::MeshHost mesh{mesh::MeshExecutors{}, MetricsRegistry::Global()};
  relay::RelayService relay;
  relay::RelayService::Options options;
  options.work_dir = (FreshDir() / "relay").string();
  options.settings.enabled = true;
  const auto started = relay.Start(mesh, options);
  ASSERT_FALSE(static_cast<bool>(started));
  EXPECT_NE(started.error().message.find("not started"), std::string::npos);
  EXPECT_FALSE(relay.Started());
}

TEST(RelayServiceTest, StopIsIdempotent) {
  relay::RelayService relay;
  EXPECT_FALSE(relay.Failure().has_value());
  relay.Stop();
  relay.Stop();
  EXPECT_FALSE(relay.Started());
  EXPECT_EQ(relay.StandingOf("acct"), relay::RelayStanding::kNotActive) << "a relay that is off keeps nobody active";
}

// pp-specs mesh-node-boundary MB003: the relay advertises its protocol through a registration of its own while it
// serves, beside another service's (the ledger role's), and takes back only its own at Stop.
TEST(RelayServiceTest, ItAdvertisesItsProtocolWhileServingAndWithdrawsOnlyItsOwn) {
  ASSERT_GE(sodium_init(), 0);
  auto harness = mesh::test::AmpMeshHarness::Create();
  ASSERT_TRUE(static_cast<bool>(harness));
  MetricsRegistry metrics;
  mesh::MeshHost mesh{mesh::MeshExecutors{}, metrics};
  ASSERT_TRUE(static_cast<bool>(mesh::test::AttachAmpStack(mesh, std::move((*harness)->stack_b), (*harness)->ma_b)));
  // What the node offers a peer at the handshake (its runtime's, which the harness keeps).
  pp::amp::AmpRuntime& runtime = *(*harness)->runtime_b;
  const auto advertises = [&runtime](const std::string& id) {
    const auto offered = runtime.LocalCapability().protocols;
    return std::find(offered.begin(), offered.end(), id) != offered.end();
  };
  const std::string other = "/pp-node/test/other-service/1.0.0";
  mesh::MeshRegistration other_service = mesh.AdvertiseProtocols({other});
  const std::filesystem::path dir = FreshDir();
  {
    // Two registrations from an earlier run: one the owner revoked (collect-only).
    auto registrations = relay::RegistrationStore::Open((dir / "relay").string(), {});
    ASSERT_TRUE(registrations);
    for (const std::string account : {"registered", "revoked"}) {
      relay::Registration r;
      r.account_id = account;
      r.registration_id = "reg-" + account;
      r.public_key = "p";
      r.kem_public_key = "k";
      r.registered_at_ms = util::NowUnixMs();
      r.expires_at_ms = r.registered_at_ms + 24LL * 3600 * 1000;
      ASSERT_TRUE((*registrations)->PutRegistration(r));
    }
    ASSERT_TRUE((*registrations)->SetCollectOnly("revoked"));
  }
  {
    relay::RelayService relay;
    relay::RelayService::Options options;
    options.work_dir = (dir / "relay").string();
    options.settings.enabled = true;
    options.settings.grace_days = 7;
    ASSERT_TRUE(static_cast<bool>(relay.Start(mesh, options)));
    EXPECT_FALSE(advertises(core::kRpcRelayProtocolId)) << "not before it serves";
    ASSERT_TRUE(static_cast<bool>(relay.Serve()));
    EXPECT_TRUE(advertises(core::kRpcRelayProtocolId));
    EXPECT_EQ(relay.StandingOf("acct"), relay::RelayStanding::kNotActive) << "not registered here";
    EXPECT_EQ(relay.StandingOf("registered"), relay::RelayStanding::kActive);
    EXPECT_EQ(relay.StandingOf("revoked"), relay::RelayStanding::kNotActive) << "collect-only: its grace runs";
    EXPECT_EQ(relay.GraceS(), 7u * 24 * 3600);
    ASSERT_TRUE(relay.Limits());
    EXPECT_EQ(relay.Limits()->Limits().grace_s, 7u * 24 * 3600);
    EXPECT_FALSE(relay.EndsAt()) << "no owner: no end notice";
    EXPECT_TRUE(advertises(other));
    relay.Stop();
    EXPECT_FALSE(advertises(core::kRpcRelayProtocolId)) << "withdrawn at Stop";
    EXPECT_TRUE(advertises(other)) << "the other service's stays";
  }
  mesh.Stop();
  // Once the service and the mesh are gone: Windows deletes no file still open (the relay's store).
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
}
