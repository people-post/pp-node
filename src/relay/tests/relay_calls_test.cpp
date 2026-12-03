#include "node/relay/RelayCalls.h"

#include "common/ValueJson.h"

#include <gtest/gtest.h>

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

std::vector<uint8_t> Frame(const std::string& json) {
  return {json.begin(), json.end()};
}

Object Decoded(const std::vector<uint8_t>& frame) {
  auto object = TryParseObject(std::string(frame.begin(), frame.end()));
  EXPECT_TRUE(object.has_value());
  return object.value_or(Object{});
}

} // namespace

// pp-specs contracts/relay/AMP.md § Frames: `{op, body}` in, `{status, code?, body}` out; PROTOCOL.md § Refusals.
TEST(RelayCallRouterTest, RoutesByOpWithTheBodyAndWhoAsked) {
  relay::RelayCallRouter router;
  std::string seen_peer;
  std::string seen_field;
  router.Add("echo", [&](const std::string& peer, const Object& body) {
    seen_peer = peer;
    seen_field = body.getString("field").value_or("");
    relay::RelayAnswer answer;
    answer.body.set("ok", true);
    return answer;
  });
  const relay::RelayAnswer answer = router.Route("QmPeer", Frame(R"({"op":"echo","body":{"field":"x"}})"));
  EXPECT_EQ(answer.status, 200);
  EXPECT_TRUE(answer.code.empty());
  EXPECT_EQ(seen_peer, "QmPeer");
  EXPECT_EQ(seen_field, "x");

  const Object frame = Decoded(relay::EncodeRelayAnswer(answer));
  EXPECT_EQ(frame.getIf<int64_t>("status"), 200);
  EXPECT_FALSE(frame.entries().contains("code")) << "no code on an accepted call";
  ASSERT_NE(frame.getObject("body"), nullptr);
  EXPECT_EQ(frame.getObject("body")->getIf<bool>("ok"), true);
}

TEST(RelayCallRouterTest, ARequestItCannotReadOrDoesNotServeIsRelayUpgradeRequired) {
  relay::RelayCallRouter router;
  router.Add("known", [](const std::string&, const Object&) { return relay::RelayAnswer{}; });
  for (const std::string& request : {std::string("not json"), std::string(R"({"body":{}})"),
                                     std::string(R"({"op":""})"), std::string(R"({"op":"future_call","body":{}})")}) {
    const relay::RelayAnswer answer = router.Route("QmPeer", Frame(request));
    EXPECT_EQ(answer.status, 400) << request;
    EXPECT_EQ(answer.code, "relay_upgrade_required") << request;
    const Object frame = Decoded(relay::EncodeRelayAnswer(answer));
    EXPECT_EQ(frame.getString("code").value_or(""), "relay_upgrade_required");
    ASSERT_NE(frame.getObject("body"), nullptr);
    EXPECT_FALSE(frame.getObject("body")->getString("error").value_or("").empty()) << "says why";
  }
  router.Remove("known");
  EXPECT_FALSE(router.Serves("known"));
}

TEST(RelayCallRouterTest, EachRefusalCarriesItsTablesStatus) {
  EXPECT_EQ(relay::RelayRefusal("wrong_audience").status, 401);
  EXPECT_EQ(relay::RelayRefusal("client_upgrade_required").status, 426);
  EXPECT_EQ(relay::RelayRefusal("invite_required").status, 403);
  EXPECT_EQ(relay::RelayRefusal("recipient_not_registered").status, 404);
  EXPECT_EQ(relay::RelayRefusal("payment_required").status, 402);
  EXPECT_EQ(relay::RelayRefusal("stranger_quota_exceeded").status, 429);
  EXPECT_EQ(relay::RelayRefusal("binding_mismatch").status, 409);
  EXPECT_EQ(relay::RelayRefusal("relay_identity_unavailable").status, 503);
  EXPECT_EQ(relay::RelayRefusal("busy").status, 503);
}
