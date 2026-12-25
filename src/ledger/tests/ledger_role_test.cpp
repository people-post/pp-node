#include "node/ledger/LedgerRole.h"

#include "mesh/testing/host_testing.h"
#include "mesh/testing/mesh_harness_support.h"
#include "ledger/network/AmpLedgerServer.h"

#include "amp/L1/Clock.h"
#include "amp/L1/MemoryDatagramIo.h"
#include "amp/link/AdpMultiaddr.h"
#include "amp/link/AmpStack.h"
#include "crypto/MlDsa.h"
#include "crypto/PeerId.h"
#include "crypto/Secret.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <optional>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "node/Names.h"

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

using namespace pp::node;
using pp::node::ledger::LedgerRole;
using namespace std::chrono_literals;

// pp-ledger platform-integration pi4: pp-node runs a ledger relay or miner on its mesh runtime, with
// the node's identity, and advertises the ledger's protocols only while their handlers are bound.

namespace {

std::unique_ptr<pp::amp::AmpStack> MakeStack(const std::shared_ptr<pp::adp::MemoryDatagramHub>& hub,
                                             const pp::adp::IpEndpoint& address, std::string* listen) {
  auto keys = crypto::MlDsa::GenerateKeyPair();
  if (!keys) {
    return nullptr;
  }
  auto identity =
      pp::amp::MshIdentity::FromSecretKey(crypto::SecretBytes::Take(std::move(keys->secret_key)), keys->public_key);
  if (!identity) {
    return nullptr;
  }
  auto peer_id = crypto::PeerIdFromMlDsaPublicKey(identity->ml_dsa_public_key);
  if (!peer_id) {
    return nullptr;
  }
  pp::amp::AmpStack::Config config;
  config.identity = std::move(*identity);
  config.local_peer_id = *peer_id;
  config.link_config = mesh::test::AmpMeshTestLinkConfig();
  auto io = std::make_shared<pp::adp::MemoryDatagramIo>(hub, address);
  auto stack = pp::amp::AmpStack::Create(io, std::make_shared<pp::adp::WallClock>(), config);
  if (!stack) {
    return nullptr;
  }
  *listen = pp::amp::FormatAdpMultiaddr(address, *peer_id).value();
  return std::move(*stack);
}

class LedgerRoleTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    dir_ =
        std::filesystem::temp_directory_path() / ("pp-node-ledger-role-test-" + std::to_string(std::random_device{}()));
    auto stack = MakeStack(hub_, pp::adp::IpEndpoint::V4(10, 6, 0, 1, 1000), &listen_);
    ASSERT_NE(stack, nullptr);
    // As a started node: it takes peers' dials and refuses opens of protocols nothing serves (a bare attach does
    // neither).
    stack->Runtime().SetAcceptInbound(true);
    stack->Runtime().SetRefuseUnhandledOpens(true);
    // Its own MeshPump, as in pp-node: the ledger's thread posts onto a driven io lane.
    ASSERT_TRUE(static_cast<bool>(
        mesh::test::AttachAmpStack(mesh_, std::move(stack), listen_, mesh::test::AttachDrive::MeshPump)));
  }
  void TearDown() override {
    mesh_.Stop();
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }
  /**
   * Whether a peer that links to the node now hears every one of the ledger's protocols in its offer (the peer's
   * MeshHost::RemoteCapability). A new peer each time: the offer is exchanged once per link.
   */
  bool AdvertisesTheLedger() {
    std::string listen;
    auto stack = MakeStack(hub_, pp::adp::IpEndpoint::V4(10, 6, 0, next_peer_++, 1000), &listen);
    if (!stack) {
      ADD_FAILURE() << "no stack for the peer";
      return false;
    }
    mesh::MeshHost peer{mesh::MeshExecutors{}, MetricsRegistry::Global()};
    if (!mesh::test::AttachAmpStack(peer, std::move(stack), listen, mesh::test::AttachDrive::MeshPump)) {
      ADD_FAILURE() << "the peer did not attach";
      return false;
    }
    const std::string node = mesh_.LocalPeerId();
    std::optional<pp::amp::CapabilityPayload> offer;
    {
      auto guest = peer.AmpGuest();
      if (!guest || !guest->RegisterEndpoint(node, listen_)) {
        ADD_FAILURE() << "the peer cannot dial the node";
        peer.Stop();
        return false;
      }
      // An open of a protocol the node does not serve: it dials, the link exchanges offers, the node refuses it.
      auto port = guest->Port("/pp-node/test/offer-probe/1.0.0", pp::amp::ChannelPolicy{});
      auto answered = std::make_shared<std::atomic<bool>>(false);
      port->Open(node, 5s, {}, [answered](pp::amp::PortOpenRoe) { answered->store(true); });
      const auto until = std::chrono::steady_clock::now() + 10s;
      while (!(offer = peer.RemoteCapability(node)) && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(10ms);
      }
      while (!answered->load() && std::chrono::steady_clock::now() < until) {
        std::this_thread::sleep_for(10ms);
      }
    } // the port goes before the peer's runtime
    peer.Stop();
    if (!offer) {
      ADD_FAILURE() << "the peer heard no offer from the node";
      return false;
    }
    for (const std::string& id : ::pp::ledger::network::AmpLedgerServer::protocolIds()) {
      if (std::find(offer->protocols.begin(), offer->protocols.end(), id) == offer->protocols.end()) {
        return false;
      }
    }
    return true;
  }
  /** A relay whose beacon never answers: it binds, then waits on its upstream until stopped. */
  void WriteRelayConfig() {
    std::filesystem::create_directories(dir_);
    std::string nobody;
    ASSERT_NE(MakeStack(hub_, pp::adp::IpEndpoint::V4(10, 6, 0, 9, 9), &nobody), nullptr);
    std::ofstream(dir_ / "config.json") << R"({"port": 18519, "beacon": ")" << nobody << R"("})";
  }

  std::shared_ptr<pp::adp::MemoryDatagramHub> hub_ = pp::adp::MemoryDatagramIo::MakeHub();
  std::filesystem::path dir_;
  std::string listen_;
  /** The next peer's host byte (10.6.0.x): each AdvertisesTheLedger links from a new one. */
  uint8_t next_peer_ = 20;
  mesh::MeshHost mesh_{mesh::MeshExecutors{}, MetricsRegistry::Global()};
};

} // namespace

TEST_F(LedgerRoleTest, ARelayAdvertisesTheLedgerWhileBoundAndWithdrawsItAtStop) {
  WriteRelayConfig();
  LedgerRole ledger;
  ASSERT_TRUE(static_cast<bool>(ledger.Start(mesh_, {LedgerRole::Role::Relay, dir_.string()})));

  const auto until = std::chrono::steady_clock::now() + 10s;
  while (!ledger.Listening() && std::chrono::steady_clock::now() < until) {
    std::this_thread::sleep_for(10ms);
  }
  ASSERT_TRUE(ledger.Listening());
  EXPECT_TRUE(AdvertisesTheLedger());
  std::ifstream in(dir_ / "listen.multiaddr");
  std::string listen;
  std::getline(in, listen);
  EXPECT_EQ(listen, listen_) << "the node's address and identity";
  EXPECT_FALSE(ledger.Failure().has_value());

  const auto stop_at = std::chrono::steady_clock::now();
  ledger.Stop();
  EXPECT_LT(std::chrono::steady_clock::now() - stop_at, 5s) << "shutdown does not wait out the startup";
  EXPECT_FALSE(ledger.Listening());
  EXPECT_FALSE(AdvertisesTheLedger()) << "withdrawn before the handlers went";
  EXPECT_FALSE(ledger.Failure().has_value()) << "a requested stop is not a failure";
}

TEST_F(LedgerRoleTest, AStoppedMeshTakesNoRole) {
  mesh_.Stop();
  LedgerRole ledger;
  EXPECT_FALSE(static_cast<bool>(ledger.Start(mesh_, {LedgerRole::Role::Relay, dir_.string()})));
}

TEST(LedgerRoleNamesTest, RelayOrMinerOnly) {
  EXPECT_EQ(LedgerRole::RoleNamed("relay"), std::optional<LedgerRole::Role>(LedgerRole::Role::Relay));
  EXPECT_EQ(LedgerRole::RoleNamed("miner"), std::optional<LedgerRole::Role>(LedgerRole::Role::Miner));
  EXPECT_FALSE(LedgerRole::RoleNamed("beacon").has_value()) << "a beacon runs standalone only";
  EXPECT_FALSE(LedgerRole::RoleNamed("").has_value());
}
