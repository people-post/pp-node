#include "node/relay/RelayEndpoint.h"

#include "common/ValueJson.h"
#include "mesh/testing/mesh_test_harness.h"
#include "mesh/testing/raw_json_exchange.h"

#include <gtest/gtest.h>
#include <sodium.h>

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
    // The harness's B accepts inbound links: B is the relay, A the client.
    ASSERT_TRUE(static_cast<bool>(h_->mgr_a().RegisterEndpoint("relay", h_->ma_b)));
    ASSERT_TRUE(static_cast<bool>(h_->mgr_b().RegisterEndpoint("client", h_->ma_a)));
  }

  /** B's links serve the relay protocol; its worker runs inline (the harness drives one lane per peer). */
  mesh::MeshChatDeps RelayDeps() {
    mesh::MeshIoContext io;
    io.post_io = h_->MakePostIoB();
    io.post_worker = [](std::function<void()> task) { task(); };
    io.local_peer_id = h_->peer_id_b;
    return mesh::MeshChatDeps{io, h_->chat_b()};
  }

  /** A asks B one call by hand, as any client would (AMP.md: one channel, one request, one answer). */
  mesh::test::RawJsonReplies Ask(const std::string& request) {
    return mesh::test::RawJsonExchange(h_->mgr_a(), [this] { h_->PumpBoth(); }, "relay", core::kRpcRelayProtocolId,
                                       {request});
  }

  std::unique_ptr<mesh::test::AmpMeshHarness> h_;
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
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(RelayDeps(), Router())));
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
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(RelayDeps(), Router())));
  const auto replies = Ask(R"({"op":"future_call","body":{}})");
  ASSERT_EQ(replies.frames.size(), 1u);
  const auto answer = TryParseObject(replies.frames.front());
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ(answer->getIf<int64_t>("status"), 400);
  EXPECT_EQ(answer->getString("code").value_or(""), "relay_upgrade_required");
}

TEST_F(RelayEndpointTest, AfterStopNothingIsServed) {
  relay::RelayEndpoint endpoint;
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(RelayDeps(), Router())));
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
  mesh::MeshChatDeps deps = RelayDeps();
  deps.io.post_after = h_->MakePostAfterB();
  ASSERT_TRUE(static_cast<bool>(endpoint.Start(deps, std::move(router))));
  const auto replies = Ask(R"({"op":"hold","body":{}})");
  ASSERT_EQ(replies.frames.size(), 1u);
  EXPECT_EQ(TryParseObject(replies.frames.front())->getString("op").value_or(""), "mail");
  EXPECT_FALSE(replies.closed) << "the relay kept the channel";
  ASSERT_NE(kept, nullptr);
  kept.reset();
}
