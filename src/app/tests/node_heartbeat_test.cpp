#include "app/NodeHeartbeat.h"

#include "common/ValueJson.h"
#include "core/tls/RelayClientHeader.h"

#include "common/metrics/MetricsRegistry.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

namespace {

struct Sent {
  std::string url;
  pp::node::Object body;
  long timeout_s = 0;
};

// Scripted transport + manual clocks; `network_error` makes the post fail.
struct Fixture {
  std::vector<Sent> sent;
  std::vector<std::pair<long, std::string>> replies; // consumed in order; the last repeats
  bool network_error = false;
  int reregisters = 0;
  bool reregister_ok = true;
  bool registered = true;
  int64_t unix_ms = 1'700'000'000'000;
  int64_t steady_ms = 1'000;
  std::map<std::string, std::string> last_headers;

  pp::node::NodeHeartbeatDeps Deps() {
    pp::node::NodeHeartbeatDeps d;
    d.base_url = "https://relay.example/api";
    d.identity = [this] {
      return registered ? pp::node::HeartbeatIdentity{"account:u1", "peer1"} : pp::node::HeartbeatIdentity{};
    };
    d.sign = [](const std::string&, const std::string&, const std::string& state,
                int64_t ts) -> pp::node::Roe<pp::node::HeartbeatSignature> {
      return pp::node::HeartbeatSignature{
          .sign_version = 4, .audience = "QmRelay", .signature = "sig-" + state + "-" + std::to_string(ts)};
    };
    d.post = [this](const std::string& url, const std::string& body, const std::map<std::string, std::string>& headers,
                    long timeout_s) -> pp::node::Roe<pp::node::HttpResponse> {
      last_headers = headers;
      Sent s;
      s.url = url;
      s.body = *pp::node::TryParseObject(body);
      s.timeout_s = timeout_s;
      sent.push_back(std::move(s));
      if (network_error) {
        return pp::node::Error("connection refused");
      }
      const size_t i = std::min(sent.size() - 1, replies.size() - 1);
      return pp::node::HttpResponse{replies[i].first, replies[i].second};
    };
    d.reregister = [this]() -> pp::node::Roe<bool> {
      ++reregisters;
      if (!reregister_ok) {
        return pp::node::Error("register failed");
      }
      return true;
    };
    d.unix_ms = [this] { return unix_ms; };
    d.steady_ms = [this] { return steady_ms; };
    return d;
  }

  void Advance(int64_t ms) {
    steady_ms += ms;
    unix_ms += ms;
  }
};

constexpr const char* kOk = R"({"success":true,"server_time":1700000000000,"state":"active"})";
constexpr int64_t kPeriod = pp::node::kHeartbeatPeriodMs;

int64_t Ts(const Sent& s) {
  return static_cast<int64_t>(*s.body.getNonNegInt("timestamp"));
}

} // namespace

TEST(NodeHeartbeatTest, SendsSignedActiveHeartbeatToContractEndpoint) {
  Fixture f;
  f.replies = {{200, kOk}};
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.Tick();
  ASSERT_EQ(f.sent.size(), 1u);
  EXPECT_EQ(f.sent[0].url, "https://relay.example/api/v1/mesh/heartbeat");
  EXPECT_EQ(f.sent[0].timeout_s, pp::node::kHeartbeatTimeoutS);
  EXPECT_EQ(f.sent[0].body.getString("account_id").value_or(""), "account:u1");
  EXPECT_EQ(f.sent[0].body.getString("peer_id").value_or(""), "peer1");
  EXPECT_EQ(f.sent[0].body.getString("state").value_or(""), "active");
  EXPECT_EQ(f.sent[0].body.getString("signature").value_or(""), "sig-active-" + std::to_string(Ts(f.sent[0])));
  // MR007-AUD: the body names the relay the heartbeat was signed for, and the version byte it signed.
  EXPECT_EQ(f.sent[0].body.getString("audience").value_or(""), "QmRelay");
  EXPECT_EQ(f.sent[0].body.getIf<int64_t>("sign_version"), 4);
}

// MR008-PIN (pp-node): a relay that does not match its address gets no heartbeat — the signer refuses — and the node keeps
// running; once the pin is in force again, heartbeats go.
TEST(NodeHeartbeatTest, NoHeartbeatWhileNothingMayBeSignedForTheRelay) {
  Fixture f;
  f.replies = {{200, kOk}};
  bool changed = true;
  pp::node::NodeHeartbeatDeps deps = f.Deps();
  auto sign = deps.sign;
  deps.sign = [&changed, sign](const std::string& account, const std::string& peer, const std::string& state,
                               int64_t ts) -> pp::node::Roe<pp::node::HeartbeatSignature> {
    if (changed) {
      return pp::node::Error("relay identity mismatch: expected QmA, presented QmB");
    }
    return sign(account, peer, state, ts);
  };
  pp::node::NodeHeartbeat hb(deps);
  hb.Tick();
  f.Advance(kPeriod);
  hb.Tick();
  EXPECT_TRUE(f.sent.empty());
  changed = false;
  f.Advance(kPeriod);
  hb.Tick();
  EXPECT_EQ(f.sent.size(), 1u);
}

// MR007-PIN (pp-node): a heartbeat refused `wrong_audience` reaches the relay's audience (which asks its identity).
TEST(NodeHeartbeatTest, AWrongAudienceRefusalIsReported) {
  Fixture f;
  f.replies = {{401, R"({"error":"Signed for another relay","code":"wrong_audience"})"}};
  std::vector<std::string> refused;
  pp::node::NodeHeartbeatDeps deps = f.Deps();
  deps.refused = [&refused](const std::string& code) { refused.push_back(code); };
  pp::node::NodeHeartbeat hb(deps);
  hb.Tick();
  EXPECT_EQ(refused, std::vector<std::string>{"wrong_audience"});
  EXPECT_EQ(f.reregisters, 0);
}

// A relay newer than this pp-node answers 426 `client_upgrade_required`: it reaches the relay's audience (whose pins
// tell the operator once, NodeUpgradeNotice), nothing re-registers, and the heartbeat waits for its period.
TEST(NodeHeartbeatTest, AnUpgradeRequiredRefusalIsReportedAndNothingReregisters) {
  Fixture f;
  f.replies = {{426, R"({"error":"This app is too old for this relay; update it","code":"client_upgrade_required"})"}};
  std::vector<std::string> refused;
  pp::node::NodeHeartbeatDeps deps = f.Deps();
  deps.refused = [&refused](const std::string& code) { refused.push_back(code); };
  pp::node::NodeHeartbeat hb(deps);
  hb.Tick();
  hb.Tick();
  EXPECT_EQ(refused, std::vector<std::string>{"client_upgrade_required"});
  EXPECT_EQ(f.reregisters, 0);
  EXPECT_EQ(f.sent.size(), 1u);
}

// T17: after a refusal sending again will not change (426, or a relay older than this node: 400
// relay_upgrade_required / unsupported_sign_version) the heartbeat goes once a day, not every period.
TEST(NodeHeartbeatTest, APermanentRefusalSlowsTheHeartbeatToDaily) {
  for (const auto& reply :
       std::vector<std::pair<long, std::string>>{{426, R"({"error":"x","code":"client_upgrade_required"})"},
                                                 {400, R"({"error":"x","code":"relay_upgrade_required"})"},
                                                 {400, R"({"error":"x","code":"unsupported_sign_version"})"}}) {
    Fixture f;
    f.replies = {reply};
    pp::node::NodeHeartbeat hb(f.Deps());
    hb.Tick();
    ASSERT_EQ(f.sent.size(), 1u);
    f.Advance(pp::node::kHeartbeatRefusedRetryMs - 1);
    hb.Tick();
    EXPECT_EQ(f.sent.size(), 1u) << reply.second << ": not before a day";
    f.Advance(1);
    hb.Tick();
    EXPECT_EQ(f.sent.size(), 2u) << reply.second;
    f.replies = {{200, kOk}};
    f.Advance(pp::node::kHeartbeatRefusedRetryMs);
    hb.Tick();
    f.Advance(kPeriod);
    hb.Tick();
    EXPECT_EQ(f.sent.size(), 4u) << "accepted again: every period";
  }
}

TEST(NodeHeartbeatTest, AnOrdinaryRefusalKeepsThePeriod) {
  Fixture f;
  f.replies = {{400, R"({"error":"x","code":"invalid_state"})"}};
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.Tick();
  f.Advance(kPeriod);
  hb.Tick();
  EXPECT_EQ(f.sent.size(), 2u);
}

// O1: the heartbeat names the build (X-PP-Client) when one is set.
TEST(NodeHeartbeatTest, TheHeartbeatCarriesTheVersionHeader) {
  Fixture f;
  f.replies = {{200, kOk}};
  const pp::node::ScopedRelayClientHeaderForTest header("pp-node/10.0.0 linux");
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.Tick();
  ASSERT_EQ(f.sent.size(), 1u);
  EXPECT_EQ(f.last_headers.at("X-PP-Client"), "pp-node/10.0.0 linux");
  EXPECT_EQ(f.last_headers.at("Content-Type"), "application/json");
}

TEST(NodeHeartbeatTest, WaitsForThePeriodBetweenSends) {
  Fixture f;
  f.replies = {{200, kOk}};
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.Tick();
  f.Advance(kPeriod - 1);
  hb.Tick();
  EXPECT_EQ(f.sent.size(), 1u);
  f.Advance(1);
  hb.Tick();
  EXPECT_EQ(f.sent.size(), 2u);
}

TEST(NodeHeartbeatTest, UnregisteredNodeSendsNothingThenStartsOnceRegistered) {
  Fixture f;
  f.replies = {{200, kOk}};
  f.registered = false;
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.Tick();
  hb.SendFinal();
  EXPECT_TRUE(f.sent.empty());
  f.registered = true;
  hb.Tick();
  EXPECT_EQ(f.sent.size(), 1u);
}

TEST(NodeHeartbeatTest, StateChangeSendsOnNextTickWithoutWaiting) {
  Fixture f;
  f.replies = {{200, kOk}};
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.Tick();
  f.Advance(1000);
  EXPECT_TRUE(hb.SetState(pp::node::HeartbeatState::Draining));
  hb.Tick();
  ASSERT_EQ(f.sent.size(), 2u);
  EXPECT_EQ(f.sent[1].body.getString("state").value_or(""), "draining");
  f.Advance(1000);
  hb.Tick();
  EXPECT_EQ(f.sent.size(), 2u) << "the change is sent once, then the normal period applies";
}

TEST(NodeHeartbeatTest, StateMovesForwardOnlyAndRetiringIsFinal) {
  Fixture f;
  pp::node::NodeHeartbeat hb(f.Deps());
  EXPECT_TRUE(hb.SetState(pp::node::HeartbeatState::Draining));
  EXPECT_TRUE(hb.SetState(pp::node::HeartbeatState::Active)) << "a drill can be undone";
  EXPECT_TRUE(hb.SetState(pp::node::HeartbeatState::Retiring));
  EXPECT_FALSE(hb.SetState(pp::node::HeartbeatState::Active));
  EXPECT_FALSE(hb.SetState(pp::node::HeartbeatState::Draining));
  EXPECT_TRUE(hb.SetState(pp::node::HeartbeatState::Retiring));
  EXPECT_EQ(hb.State(), pp::node::HeartbeatState::Retiring);
}

TEST(NodeHeartbeatTest, ParsesOnlyKnownStates) {
  EXPECT_EQ(pp::node::ParseHeartbeatState("draining"), pp::node::HeartbeatState::Draining);
  EXPECT_FALSE(pp::node::ParseHeartbeatState("sleeping"));
  EXPECT_FALSE(pp::node::ParseHeartbeatState(""));
}

TEST(NodeHeartbeatTest, TimestampsStrictlyIncreaseEvenWhenClockStalls) {
  Fixture f;
  f.replies = {{200, kOk}};
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.Tick();
  hb.SetState(pp::node::HeartbeatState::Draining);
  hb.Tick(); // same unix_ms
  hb.SetState(pp::node::HeartbeatState::Active);
  f.unix_ms -= 5000; // clock stepped back
  hb.Tick();
  ASSERT_EQ(f.sent.size(), 3u);
  EXPECT_LT(Ts(f.sent[0]), Ts(f.sent[1]));
  EXPECT_LT(Ts(f.sent[1]), Ts(f.sent[2]));
}

TEST(NodeHeartbeatTest, NotRegisteredReRegistersWithBackoffAndSuccessResets) {
  Fixture f;
  f.replies = {{404, R"({"error":"x","code":"not_registered"})"}};
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.Tick(); // 404 -> re-register now, retry right away
  EXPECT_EQ(f.reregisters, 1);
  hb.Tick(); // 404 again, backoff (10s) not elapsed
  EXPECT_EQ(f.reregisters, 1);
  ASSERT_EQ(f.sent.size(), 2u);
  f.Advance(5'000);
  hb.Tick();
  EXPECT_EQ(f.sent.size(), 2u) << "waits for the backoff";
  f.Advance(5'000);
  hb.Tick(); // backoff elapsed: send 404s, re-register (delay now 20s)
  EXPECT_EQ(f.reregisters, 2);
  f.Advance(20'000);
  hb.Tick();
  EXPECT_EQ(f.reregisters, 3);
  EXPECT_LE(f.sent.size(), 6u);

  f.replies = {{200, kOk}};
  const size_t before = f.sent.size();
  f.Advance(kPeriod);
  hb.Tick();
  ASSERT_EQ(f.sent.size(), before + 1);
  f.replies = {{404, R"({"code":"registration_expired"})"}};
  f.Advance(kPeriod);
  const int regs = f.reregisters;
  hb.Tick();
  EXPECT_EQ(f.reregisters, regs + 1) << "a success reset the backoff";
}

TEST(NodeHeartbeatTest, FailedReRegistrationWaitsForBackoff) {
  Fixture f;
  f.replies = {{404, R"({"code":"not_registered"})"}};
  f.reregister_ok = false;
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.Tick();
  EXPECT_EQ(f.reregisters, 1);
  const size_t sent = f.sent.size();
  f.Advance(9'000);
  hb.Tick();
  EXPECT_EQ(f.sent.size(), sent);
  EXPECT_EQ(f.reregisters, 1);
}

TEST(NodeHeartbeatTest, UnknownPeerDoesNotReRegisterAndRetriesNextPeriod) {
  Fixture f;
  f.replies = {{404, R"({"code":"unknown_peer"})"}};
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.Tick();
  f.Advance(1000);
  hb.Tick();
  EXPECT_EQ(f.reregisters, 0);
  EXPECT_EQ(f.sent.size(), 1u);
  f.Advance(kPeriod);
  hb.Tick();
  EXPECT_EQ(f.sent.size(), 2u);
}

TEST(NodeHeartbeatTest, StaleTimestampSkipsToNextPeriod) {
  Fixture f;
  f.replies = {{409, R"({"code":"stale_timestamp"})"}};
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.Tick();
  f.Advance(1000);
  hb.Tick();
  EXPECT_EQ(f.sent.size(), 1u);
  EXPECT_EQ(f.reregisters, 0);
}

/** The `pp_node_heartbeat_total{result=...}` count in the global registry (other tests count there too). */
int64_t HeartbeatCount(const std::string& result) {
  const std::string text = pp::node::MetricsRegistry::Global().RenderPrometheus();
  const std::string key = "pp_node_heartbeat_total{result=\"" + result + "\"} ";
  const size_t at = text.find(key);
  return at == std::string::npos ? -1 : std::stoll(text.substr(at + key.size()));
}

TEST(NodeHeartbeatTest, UnauthorizedIsCountedAndRetriedNextPeriod) {
  const int64_t before = HeartbeatCount("auth");
  Fixture f;
  f.replies = {{401, R"({"error":"bad signature","server_time":1700000200000})"}}; // 200 s ahead
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.Tick();
  f.Advance(1000);
  hb.Tick();
  EXPECT_EQ(f.sent.size(), 1u);
  EXPECT_EQ(f.reregisters, 0);
  const std::string text = pp::node::MetricsRegistry::Global().RenderPrometheus();
  EXPECT_EQ(HeartbeatCount("auth"), std::max<int64_t>(before, 0) + 1) << text;
  EXPECT_NE(text.find("pp_node_heartbeat_clock_skew_seconds 200"), std::string::npos) << text;
}

TEST(NodeHeartbeatTest, NetworkAndServerErrorsRetryNextPeriodWithoutStacking) {
  Fixture f;
  f.network_error = true;
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.Tick();
  f.Advance(1000);
  hb.Tick();
  EXPECT_EQ(f.sent.size(), 1u);
  f.network_error = false;
  f.replies = {{503, "unavailable"}, {429, ""}};
  f.Advance(kPeriod);
  hb.Tick();
  EXPECT_EQ(f.sent.size(), 2u);
  f.Advance(kPeriod);
  hb.Tick();
  EXPECT_EQ(f.sent.size(), 3u);
  EXPECT_EQ(f.reregisters, 0);
}

TEST(NodeHeartbeatTest, SendFinalReportsRetiringWithShortTimeoutAndSurvivesFailure) {
  Fixture f;
  f.network_error = true;
  pp::node::NodeHeartbeat hb(f.Deps());
  hb.SendFinal();
  ASSERT_EQ(f.sent.size(), 1u);
  EXPECT_EQ(f.sent[0].body.getString("state").value_or(""), "retiring");
  EXPECT_EQ(f.sent[0].timeout_s, pp::node::kHeartbeatFinalTimeoutS);
  EXPECT_EQ(f.reregisters, 0);
  EXPECT_EQ(hb.State(), pp::node::HeartbeatState::Retiring);
}
