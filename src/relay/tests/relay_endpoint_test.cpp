#include "node/relay/RelayEndpoint.h"

#include "common/ValueJson.h"
#include "amp/L3/ChannelPolicy.h"
#include "common/metrics/MetricsRegistry.h"
#include "mesh/host/MeshHost.h"
#include "mesh/testing/host_testing.h"
#include "mesh/testing/mesh_test_harness.h"
#include "mesh/testing/raw_json_exchange.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <chrono>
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

namespace {

class RelayEndpointTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    auto created = mesh::test::AmpMeshHarness::Create();
    ASSERT_TRUE(static_cast<bool>(created));
    h_ = std::move(*created);
    // The harness's B accepts inbound links: B is the relay, A the client. B's stack runs under a mesh host, as in
    // pp-node, driven by the harness (runtime_b stays its runtime); the relay serves on Amp's port from its guest
    // view. The host has no executors: the calls run inline, on B's lane.
    ASSERT_TRUE(static_cast<bool>(mesh::test::AttachAmpStack(host_b_, std::move(h_->stack_b), h_->ma_b)));
    ASSERT_TRUE(static_cast<bool>(h_->runtime_a->RegisterEndpoint("relay", h_->ma_b)));
    ASSERT_TRUE(static_cast<bool>(h_->runtime_b->RegisterEndpoint("client", h_->ma_a)));
  }

  void TearDown() override {
    // The endpoints (and their ports) went with each test's body, before the runtime: the product's order.
    host_b_.Stop();
  }

  /** A asks B one call by hand, as any client would (AMP.md: one channel, one request, one answer). */
  mesh::test::RawJsonReplies Ask(const std::string& request) {
    return mesh::test::RawJsonExchange(*h_->runtime_a, [this] { h_->PumpBoth(); }, "relay", core::kRpcRelayProtocolId,
                                       {request});
  }

  std::unique_ptr<mesh::test::AmpMeshHarness> h_;
  MetricsRegistry metrics_;
  mesh::MeshHost host_b_{mesh::MeshExecutors{}, metrics_};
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
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(host_b_, Router())));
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
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(host_b_, Router())));
  const auto replies = Ask(R"({"op":"future_call","body":{}})");
  ASSERT_EQ(replies.frames.size(), 1u);
  const auto answer = TryParseObject(replies.frames.front());
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ(answer->getIf<int64_t>("status"), 400);
  EXPECT_EQ(answer->getString("code").value_or(""), "relay_upgrade_required");
}

TEST_F(RelayEndpointTest, AfterStopNothingIsServed) {
  relay::RelayEndpoint endpoint;
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(host_b_, Router())));
  endpoint.Stop();
  EXPECT_FALSE(endpoint.Serving());
  const auto replies = Ask(R"({"op":"whoami","body":{}})");
  EXPECT_TRUE(replies.frames.empty());
}

// The server reads one request per channel: a second frame on it is never answered.
TEST_F(RelayEndpointTest, FramesAfterTheRequestAreIgnored) {
  relay::RelayEndpoint endpoint;
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(host_b_, Router())));
  const auto replies = mesh::test::RawJsonExchange(
      *h_->runtime_a, [this] { h_->PumpBoth(); }, "relay", core::kRpcRelayProtocolId,
      {R"({"op":"whoami","body":{}})", R"({"op":"whoami","body":{}})"}, 2);
  ASSERT_EQ(replies.frames.size(), 1u) << "one answer";
  EXPECT_TRUE(replies.closed) << "then the channel ends";
}

/** A router with a held op, "hold", that holds its channel, sends `{op: "mail"}` and keeps it in `kept`. */
relay::RelayCallRouter HoldingRouter(std::vector<std::shared_ptr<pp::amp::ServedReply>>& kept, int& calls) {
  relay::RelayCallRouter router = Router();
  router.AddHeld(
      "hold", [&kept, &calls](const std::string&, const Object&, const std::shared_ptr<pp::amp::ServedReply>& reply) {
        ++calls;
        if (!reply->Hold()) {
          return std::optional<relay::RelayAnswer>(relay::RelayRefusal("rate_limited"));
        }
        const std::string mail = R"({"op":"mail"})";
        (void)reply->Send({mail.begin(), mail.end()});
        kept.push_back(reply);
        return std::optional<relay::RelayAnswer>{};
      });
  return router;
}

// AMP.md § watch: a held call's channel stays open; what the service sends on it later reaches the client.
TEST_F(RelayEndpointTest, AHeldCallKeepsItsChannelAndItsFramesArrive) {
  std::vector<std::shared_ptr<pp::amp::ServedReply>> kept;
  int calls = 0;
  relay::RelayEndpoint endpoint;
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(host_b_, HoldingRouter(kept, calls))));
  const auto replies = Ask(R"({"op":"hold","body":{}})");
  ASSERT_EQ(replies.frames.size(), 1u);
  EXPECT_EQ(TryParseObject(replies.frames.front())->getString("op").value_or(""), "mail");
  EXPECT_FALSE(replies.closed) << "the relay kept the channel";
  ASSERT_EQ(kept.size(), 1u);
  kept.clear();
}

// AMP.md § watch: `{"op":"ping"}` on a held channel every interval (30 s; shortened here); a later frame from the client
// is ignored (its handler ran once).
TEST_F(RelayEndpointTest, AHeldCallIsPingedAndFramesAfterItsRequestAreIgnored) {
  std::vector<std::shared_ptr<pp::amp::ServedReply>> kept;
  int calls = 0;
  pp::amp::ServedProtocol protocol = relay::RelayEndpoint::Protocol();
  protocol.held_keepalive.interval = std::chrono::milliseconds{50};
  relay::RelayEndpoint endpoint;
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(host_b_, HoldingRouter(kept, calls), protocol)));
  const auto replies = mesh::test::RawJsonExchange(
      *h_->runtime_a, [this] { h_->PumpBoth(); }, "relay", core::kRpcRelayProtocolId,
      {R"({"op":"hold","body":{}})", R"({"op":"hold","body":{}})"}, 3);
  ASSERT_EQ(replies.frames.size(), 3u);
  EXPECT_EQ(replies.frames[0], R"({"op":"mail"})");
  EXPECT_EQ(replies.frames[1], R"({"op":"ping"})");
  EXPECT_EQ(replies.frames[2], R"({"op":"ping"})");
  EXPECT_FALSE(replies.closed);
  EXPECT_EQ(calls, 1) << "the second frame was not a request";
  kept.clear();
}

// A held call past the caps is not held; the handler answers in the protocol.
TEST_F(RelayEndpointTest, AHoldPastThePeersCapIsRefused) {
  std::vector<std::shared_ptr<pp::amp::ServedReply>> kept;
  int calls = 0;
  pp::amp::ServedProtocol protocol = relay::RelayEndpoint::Protocol();
  protocol.max_held_per_peer = 1;
  relay::RelayEndpoint endpoint;
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(host_b_, HoldingRouter(kept, calls), protocol)));
  mesh::test::RawJsonReplies second;
  const auto first = mesh::test::RawJsonExchange(
      *h_->runtime_a,
      [&] {
        h_->PumpBoth();
        if (kept.size() == 1 && calls == 1) { // the first is held: a second while it is
          second = Ask(R"({"op":"hold","body":{}})");
        }
      },
      "relay", core::kRpcRelayProtocolId, {R"({"op":"hold","body":{}})"}, 1);
  ASSERT_EQ(first.frames.size(), 1u);
  ASSERT_EQ(second.frames.size(), 1u);
  const auto refused = TryParseObject(second.frames.front());
  ASSERT_TRUE(refused.has_value());
  EXPECT_EQ(refused->getString("code").value_or(""), "rate_limited");
  EXPECT_EQ(refused->getIf<int64_t>("status"), 429);
  EXPECT_TRUE(second.closed);
  kept.clear();
}

// The wire stays: each inbound channel is bound as the relay always did — control class, the control JSON frame
// limit, more than one read (a held call), no read timeout (the request's own, 8 s) — and a held call is pinged with
// the same bytes every 30 s.
TEST(RelayEndpointPolicyTest, TheProtocolIsTheOneTheRelayAlwaysServed) {
  const pp::amp::ServedProtocol protocol = relay::RelayEndpoint::Protocol();
  EXPECT_EQ(protocol.protocol_id, "/pp/rpc/relay/1.0.0");
  const pp::amp::ChannelPolicy& policy = protocol.policy;
  const pp::amp::ChannelPolicy control = pp::amp::ControlJsonChannelPolicy();
  EXPECT_EQ(policy.cls, pp::amp::ChannelClass::Control);
  EXPECT_EQ(policy.max_message_bytes, control.max_message_bytes);
  EXPECT_EQ(policy.max_message_bytes, 256u * 1024) << "AMP.md § Limits";
  EXPECT_FALSE(policy.read_once);
  EXPECT_EQ(policy.read_timeout, std::chrono::milliseconds{0});
  EXPECT_EQ(policy.keepalive, control.keepalive);
  EXPECT_FALSE(protocol.reply_policy.has_value());
  EXPECT_EQ(protocol.request_deadline, std::chrono::milliseconds{8000});
  EXPECT_EQ(protocol.held_keepalive.interval, std::chrono::milliseconds{30000});
  const std::string ping = R"({"op":"ping"})";
  EXPECT_EQ(protocol.held_keepalive.bytes, std::vector<uint8_t>(ping.begin(), ping.end()));
  EXPECT_EQ(protocol.max_held_per_peer, relay::RelayEndpoint::kMaxHeldPerPeer);
  EXPECT_EQ(protocol.max_held_total, relay::RelayEndpoint::kMaxHeldTotal);
}

TEST(RelayEndpointPolicyTest, AMeshNotStartedServesNothing) {
  MetricsRegistry metrics;
  mesh::MeshHost not_started{mesh::MeshExecutors{}, metrics};
  relay::RelayEndpoint endpoint;
  EXPECT_FALSE(static_cast<bool>(endpoint.Start(not_started, relay::RelayCallRouter{})));
  EXPECT_FALSE(endpoint.Serving());
}
