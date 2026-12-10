#include "node/relay/RelayEndpoint.h"

#include "common/ValueJson.h"
#include "amp/L3/ChannelPolicy.h"
#include "common/metrics/MetricsRegistry.h"
#include "mesh/connectivity/MeshConnectivity.h"
#include "mesh/host/MeshHost.h"
#include "mesh/testing/host_testing.h"
#include "mesh/testing/mesh_test_harness.h"
#include "mesh/testing/raw_json_exchange.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <chrono>
#include <memory>
#include <string>

#include "node/Names.h"

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

using namespace pp::node;

namespace {

class RelayEndpointTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    auto created = mesh::test::AmpMeshHarness::Create();
    ASSERT_TRUE(static_cast<bool>(created));
    h_ = std::move(*created);
    // The harness's B accepts inbound links: B is the relay, A the client. B's stack runs under a mesh host, as in
    // pp-node, driven by the harness (runtime_b stays its runtime); its connectivity makes the relay's port. The host
    // has no executors: the calls run inline, on B's lane.
    ASSERT_TRUE(static_cast<bool>(mesh::test::AttachAmpStack(host_b_, std::move(h_->stack_b), h_->ma_b)));
    mesh::MeshConnectivityDeps deps;
    deps.mesh = [this]() { return &host_b_; };
    connectivity_b_.SetDeps(std::move(deps));
    connectivity_b_.Wire();
    ASSERT_TRUE(static_cast<bool>(h_->runtime_a->RegisterEndpoint("relay", h_->ma_b)));
    ASSERT_TRUE(static_cast<bool>(h_->runtime_b->RegisterEndpoint("client", h_->ma_a)));
  }

  void TearDown() override {
    // The product's order (pp-cpp-mesh THREADING.md § Shutdown order): the ports go before the runtime.
    connectivity_b_.InvalidateAsyncOps();
    host_b_.Stop();
    connectivity_b_.ResetAfterMeshStop();
    connectivity_b_.Clear();
  }

  /** A asks B one call by hand, as any client would (AMP.md: one channel, one request, one answer). */
  mesh::test::RawJsonReplies Ask(const std::string& request) {
    return mesh::test::RawJsonExchange(*h_->runtime_a, [this] { h_->PumpBoth(); }, "relay", core::kRpcRelayProtocolId,
                                       {request});
  }

  std::unique_ptr<mesh::test::AmpMeshHarness> h_;
  MetricsRegistry metrics_;
  mesh::MeshHost host_b_{mesh::MeshExecutors{}, metrics_};
  mesh::MeshConnectivity connectivity_b_;
};

relay::RelayCallRouter Router() {
  relay::RelayCallRouter router;
  router.Add("whoami", [](const std::string& peer, const Object&) {
    relay::RelayAnswer answer;
    answer.body.set("peer_id", peer);
    return answer;
  });
  return router;
}

} // namespace

// pp-specs contracts/relay/AMP.md: the first frame back answers the request, with the caller the session proved.
TEST_F(RelayEndpointTest, ACallIsAnsweredOnItsChannelAndTheChannelEnds) {
  relay::RelayEndpoint endpoint;
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(connectivity_b_, Router())));
  const auto replies = Ask(R"({"op":"whoami","body":{}})");
  ASSERT_TRUE(replies.opened);
  ASSERT_EQ(replies.frames.size(), 1u);
  const auto answer = TryParseObject(replies.frames.front());
  ASSERT_TRUE(answer.has_value()) << replies.frames.front();
  EXPECT_EQ(answer->getIf<int64_t>("status"), 200);
  ASSERT_NE(answer->getObject("body"), nullptr);
  EXPECT_EQ(answer->getObject("body")->getString("peer_id").value_or(""), h_->peer_id_a) << "the session's";
}

TEST_F(RelayEndpointTest, ACallItDoesNotServeIsAnsweredNeverMetWithSilence) {
  relay::RelayEndpoint endpoint;
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(connectivity_b_, Router())));
  const auto replies = Ask(R"({"op":"future_call","body":{}})");
  ASSERT_EQ(replies.frames.size(), 1u);
  const auto answer = TryParseObject(replies.frames.front());
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ(answer->getIf<int64_t>("status"), 400);
  EXPECT_EQ(answer->getString("code").value_or(""), "relay_upgrade_required");
}

TEST_F(RelayEndpointTest, AfterStopNothingIsServed) {
  relay::RelayEndpoint endpoint;
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(connectivity_b_, Router())));
  endpoint.Stop();
  EXPECT_FALSE(endpoint.Serving());
  const auto replies = Ask(R"({"op":"whoami","body":{}})");
  EXPECT_TRUE(replies.frames.empty());
}

// AMP.md § watch: a held call's channel stays open; what the service sends on its stream later reaches the client.
TEST_F(RelayEndpointTest, AHeldCallKeepsItsChannelAndItsFramesArrive) {
  std::shared_ptr<relay::RelayStream> kept;
  relay::RelayCallRouter router = Router();
  router.AddHeld("hold", [&](const std::string&, const Object&, std::shared_ptr<relay::RelayStream> stream) {
    Object frame;
    frame.set("op", "mail");
    stream->Send(frame);
    kept = std::move(stream);
    return std::optional<relay::RelayAnswer>{};
  });
  relay::RelayEndpoint endpoint;
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(connectivity_b_, std::move(router))));
  const auto replies = Ask(R"({"op":"hold","body":{}})");
  ASSERT_EQ(replies.frames.size(), 1u);
  EXPECT_EQ(TryParseObject(replies.frames.front())->getString("op").value_or(""), "mail");
  EXPECT_FALSE(replies.closed) << "the relay kept the channel";
  ASSERT_NE(kept, nullptr);
  kept.reset();
}

// The wire stays (pp-dude capability-repos CR031 step 9): the port binds each inbound channel as the relay always did —
// control class, the control JSON frame limit, more than one read (a held call), no read timeout (the request's own).
TEST(RelayEndpointPolicyTest, TheInboundPolicyIsTheOneTheRelayAlwaysServedWith) {
  const pp::amp::ChannelPolicy policy = relay::RelayEndpoint::InboundPolicy();
  const pp::amp::ChannelPolicy control = pp::amp::ControlJsonChannelPolicy();
  EXPECT_EQ(policy.cls, pp::amp::ChannelClass::Control);
  EXPECT_EQ(policy.max_message_bytes, control.max_message_bytes);
  EXPECT_FALSE(policy.read_once);
  EXPECT_EQ(policy.read_timeout, std::chrono::milliseconds{0});
  EXPECT_EQ(policy.keepalive, control.keepalive);
}

TEST(RelayEndpointPolicyTest, AConnectivityNotWiredToAMeshServesNothing) {
  mesh::MeshConnectivity unwired;
  relay::RelayEndpoint endpoint;
  EXPECT_FALSE(static_cast<bool>(endpoint.Start(unwired, relay::RelayCallRouter{})));
  EXPECT_FALSE(endpoint.Serving());
}
