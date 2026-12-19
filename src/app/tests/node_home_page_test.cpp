#include "app/NodeHomePage.h"

#include <gtest/gtest.h>
#include <qrcodegen.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <string>
#include <thread>

namespace pp::node {
namespace {

using namespace std::chrono_literals;

StatusHttpRequest Get(const std::string& path = "/") {
  StatusHttpRequest request;
  request.method = "GET";
  request.path = path;
  request.host = "192.168.1.10:18518";
  request.remote_addr = "192.168.1.23";
  return request;
}

StatusHttpRequest PostForm(const std::string& body, const std::string& token) {
  StatusHttpRequest request = Get("/setup");
  request.method = "POST";
  request.content_type = "application/x-www-form-urlencoded";
  request.origin = "http://192.168.1.10:18518";
  request.has_origin = true;
  request.body = "token=" + token + "&" + body;
  return request;
}

/** Answers GET / until the page asks for a PIN (AskPin runs on another thread). */
bool WaitForForm(NodeHomePage& page) {
  for (int i = 0; i < 200; ++i) {
    auto answer = page.Handle(Get());
    if (answer && answer->body.find("<form") != std::string::npos) {
      return true;
    }
    std::this_thread::sleep_for(10ms);
  }
  return false;
}

TEST(NodeHomePageTest, OnlyHomeClients) {
  for (const char* address : {"127.0.0.1", "10.1.2.3", "172.16.0.1", "172.31.255.1", "192.168.0.9", "169.254.1.1",
                              "::1", "fd12::1", "fe80::1", "::ffff:192.168.1.2"}) {
    EXPECT_TRUE(NodeHomePage::IsPrivateClient(address)) << address;
  }
  for (const char* address : {"", "8.8.8.8", "172.32.0.1", "100.64.0.1", "2001:db8::1", "::ffff:8.8.8.8", "nonsense"}) {
    EXPECT_FALSE(NodeHomePage::IsPrivateClient(address)) << address;
  }
}

TEST(NodeHomePageTest, OnlyHomeHostNames) {
  for (const char* host : {"192.168.1.10:18518", "192.168.1.10", "pp-node.local:18518", "pp-node", "router.lan",
                           "box.home.arpa", "[fe80::1]:18518", "localhost:18518"}) {
    EXPECT_TRUE(NodeHomePage::IsHomeHost(host)) << host;
  }
  for (const char* host : {"", "attacker.example:18518", "pp-node.local.attacker.example", "[nope", "a b.local"}) {
    EXPECT_FALSE(NodeHomePage::IsHomeHost(host)) << host;
  }
}

TEST(NodeHomePageTest, LeavesOtherPathsToTheStatusRoutes) {
  NodeHomePage page("tok");
  EXPECT_FALSE(page.Handle(Get("/status")));
  EXPECT_FALSE(page.Handle(Get("/metrics")));
  EXPECT_TRUE(page.Handle(Get("/")));
}

TEST(NodeHomePageTest, RefusesClientsAndNamesFromOutside) {
  NodeHomePage page("tok");
  auto outside = Get();
  outside.remote_addr = "203.0.113.9";
  EXPECT_EQ(page.Handle(outside)->status_code, 403);
  auto rebound = Get();
  rebound.host = "attacker.example:18518";
  EXPECT_EQ(page.Handle(rebound)->status_code, 403);
}

TEST(NodeHomePageTest, ANewNodeTakesItsPinTwiceThenRuns) {
  NodeHomePage page("tok");
  std::string tried;
  auto asked = std::async(std::launch::async, [&] {
    return page.AskPin(
        true, KeptPinPlace{"/var/lib/pp-node-pin/pin", false},
        [&](const SecretText& pin) -> Roe<void> {
          tried = pin.Reveal();
          return {};
        },
        [] { return false; });
  });
  ASSERT_TRUE(WaitForForm(page));
  const auto form = page.Handle(Get());
  EXPECT_NE(form->body.find("name=\"pin2\""), std::string::npos) << "asked twice";
  EXPECT_NE(form->body.find("value=\"tok\""), std::string::npos);
  EXPECT_NE(form->body.find("holds no PIN"), std::string::npos) << "kept apart: says a copy holds none";

  EXPECT_EQ(page.Handle(PostForm("pin=123456&pin2=123457", "tok"))->status_code, 400) << "differ";
  EXPECT_EQ(page.Handle(PostForm("pin=12345&pin2=12345", "tok"))->status_code, 400) << "too short";
  EXPECT_EQ(page.Handle(PostForm("pin=12345a&pin2=12345a", "tok"))->status_code, 400) << "digits only";
  EXPECT_EQ(page.Handle(PostForm("pin=123456&pin2=123456", "other"))->status_code, 403) << "token";
  auto cross = PostForm("pin=123456&pin2=123456", "tok");
  cross.origin = "http://attacker.example";
  EXPECT_EQ(page.Handle(cross)->status_code, 403) << "origin";
  auto plain = PostForm("pin=123456&pin2=123456", "tok");
  plain.content_type = "text/plain";
  EXPECT_EQ(page.Handle(plain)->status_code, 415);
  EXPECT_TRUE(tried.empty()) << "nothing tried until the form is right";

  EXPECT_EQ(page.Handle(PostForm("pin=246810&pin2=246810", "tok"))->status_code, 200);
  auto pin = asked.get();
  ASSERT_TRUE(pin) << pin.error().message;
  EXPECT_EQ(pin->Reveal(), "246810");
  EXPECT_EQ(tried, "246810");
  EXPECT_EQ(page.Handle(PostForm("pin=246810&pin2=246810", "tok"))->status_code, 409) << "asked no more";

  page.SetRunning("QmPeer", KeptPinPlace{"/data/pp-node-pin", true});
  const auto running = page.Handle(Get());
  EXPECT_NE(running->body.find("QmPeer"), std::string::npos);
  EXPECT_NE(running->body.find("does <strong>not</strong> protect"), std::string::npos) << "inside: says so";
}

TEST(NodeHomePageTest, ALostPinIsAskedOnceAndWrongOnesAreLimited) {
  auto now = std::chrono::steady_clock::time_point{};
  NodeHomePage page("tok", [&now] { return now; });
  std::atomic<int> tries{0};
  auto asked = std::async(std::launch::async, [&] {
    return page.AskPin(
        false, KeptPinPlace{"/data/pp-node-pin", true},
        [&](const SecretText& pin) -> Roe<void> {
          ++tries;
          if (pin.Reveal() != "135790") {
            return Error("wrong PIN");
          }
          return {};
        },
        [] { return false; });
  });
  ASSERT_TRUE(WaitForForm(page));
  EXPECT_EQ(page.Handle(Get())->body.find("name=\"pin2\""), std::string::npos) << "asked once";
  for (size_t i = 0; i < NodeHomePage::kTriesPerMinute; ++i) {
    EXPECT_EQ(page.Handle(PostForm("pin=000000", "tok"))->status_code, 403);
  }
  EXPECT_EQ(page.Handle(PostForm("pin=135790", "tok"))->status_code, 429) << "five a minute";
  EXPECT_EQ(tries.load(), static_cast<int>(NodeHomePage::kTriesPerMinute));
  now += 61s;
  EXPECT_EQ(page.Handle(PostForm("pin=135790", "tok"))->status_code, 200);
  auto pin = asked.get();
  ASSERT_TRUE(pin);
  EXPECT_EQ(pin->Reveal(), "135790");
}

TEST(NodeHomePageTest, AStopEndsTheWait) {
  NodeHomePage page("tok");
  std::atomic<bool> stop{false};
  auto asked = std::async(std::launch::async, [&] {
    return page.AskPin(
        true, KeptPinPlace{}, [](const SecretText&) -> Roe<void> { return {}; }, [&stop] { return stop.load(); });
  });
  ASSERT_TRUE(WaitForForm(page));
  stop = true;
  EXPECT_FALSE(asked.get());
}

TEST(NodeHomePageTest, WithoutATokenEveryRouteIsForHomeClients) {
  NodeHomePage page("tok", {}, /*private_only=*/true);
  auto outside = Get("/metrics");
  outside.remote_addr = "203.0.113.9";
  ASSERT_TRUE(page.Handle(outside));
  EXPECT_EQ(page.Handle(outside)->status_code, 403);
  EXPECT_FALSE(page.Handle(Get("/metrics"))) << "a home client gets the status routes";
}

TEST(NodeHomePageTest, ABridgeIsSuspectedFromContainerAddressesOnly) {
  for (const char* address : {"172.17.0.2", "172.31.4.5", "10.88.0.3", "10.0.2.15"}) {
    EXPECT_TRUE(NodeHomePage::IsContainerDefaultAddress(address)) << address;
  }
  for (const char* address : {"172.16.0.2", "192.168.1.4", "10.0.1.15", "10.1.88.2", "fd00::1"}) {
    EXPECT_FALSE(NodeHomePage::IsContainerDefaultAddress(address)) << address;
  }
  EXPECT_TRUE(NodeHomePage::BridgeSuspected(true, {"172.18.0.4"}));
  EXPECT_FALSE(NodeHomePage::BridgeSuspected(false, {"172.18.0.4"})) << "not in a container";
  EXPECT_FALSE(NodeHomePage::BridgeSuspected(true, {"172.18.0.4", "192.168.1.20"})) << "the host's network";
  EXPECT_FALSE(NodeHomePage::BridgeSuspected(true, {})) << "nothing to go by";
}

TEST(NodeHomePageTest, OnABridgeThePageSaysSoAndRefusesTheBridgesClients) {
  NodeHomePage page("tok");
  NodeHomePage::Reach reach{"unreachable", {"unreachable", "no_router_protocol"}};
  page.SetRunning("QmPeer", KeptPinPlace{}, [&reach] { return reach; });
  page.SetBridgeSuspected(true);
  auto proxied = Get();
  proxied.remote_addr = "172.17.0.1";
  EXPECT_EQ(page.Handle(proxied)->status_code, 403) << "a bridge's proxy makes every client look local";
  auto home = Get();
  home.remote_addr = "127.0.0.1";
  home.host = "127.0.0.1:18518";
  auto shown = page.Handle(home);
  EXPECT_NE(shown->body.find("bridge network"), std::string::npos);
  EXPECT_NE(shown->body.find("Not reachable."), std::string::npos);
  EXPECT_NE(shown->body.find("answered no request to open a port"), std::string::npos) << "the reason in a sentence";
  EXPECT_NE(shown->body.find("To try: Turn on UPnP"), std::string::npos) << "one thing to try";
  EXPECT_NE(shown->body.find("devices on this home network"), std::string::npos);
  reach.facts.reason = "forward_unverified";
  EXPECT_NE(page.Handle(home)->body.find("bridge network"), std::string::npos) << "a forward to the host: unverified";
  reach.facts.reason = "";
  EXPECT_NE(page.Handle(home)->body.find("bridge network"), std::string::npos) << "no reason given";
  reach.facts.reason = "carrier_nat";
  EXPECT_EQ(page.Handle(home)->body.find("bridge network"), std::string::npos) << "not the bridge's doing";
  reach = {"reachable", {"mapped", ""}};
  shown = page.Handle(home);
  EXPECT_EQ(shown->body.find("bridge network"), std::string::npos) << "reachable anyway: no hint";
  EXPECT_NE(shown->body.find("Reachable directly."), std::string::npos) << "mapped is direct to the owner";
  EXPECT_EQ(shown->body.find("To try"), std::string::npos) << "nothing to try";
}

// HN008: through a public node, with why it is not direct and one thing to try; checking before the first verdict.
TEST(NodeHomePageTest, ThePageGivesOneOfThreeAnswersWithItsReason) {
  NodeHomePage page("tok");
  NodeHomePage::Reach reach{"blocked", {"relayed", "carrier_nat"}};
  page.SetRunning("QmPeer", KeptPinPlace{}, [&reach] { return reach; });
  auto home = Get();
  home.remote_addr = "127.0.0.1";
  home.host = "127.0.0.1:18518";
  auto shown = page.Handle(home);
  EXPECT_NE(shown->body.find("Reachable through a public node."), std::string::npos);
  EXPECT_NE(shown->body.find("carrier NAT"), std::string::npos);
  EXPECT_NE(shown->body.find("To try: Ask the provider"), std::string::npos);
  EXPECT_EQ(shown->body.find("devices on this home network"), std::string::npos) << "it is reached";
  reach = {};
  EXPECT_NE(page.Handle(home)->body.find("Checking how the node can be reached."), std::string::npos);
}

// HN006: the running page says it is up first, then its reach, then in use and payment.
TEST(NodeHomePageTest, ThePageSaysUpThenReachThenInUse) {
  NodeHomePage page("tok");
  NodeHomePage::Reach reach{"reachable", {"direct", ""}};
  page.SetRunning("QmPeer", KeptPinPlace{}, [&reach] { return reach; });
  auto home = Get();
  home.remote_addr = "127.0.0.1";
  home.host = "127.0.0.1:18518";
  EXPECT_EQ(page.Handle(home)->body.find("In use:"), std::string::npos) << "nothing set: no status lines";
  page.SetOwnerStatus([] {
    return std::vector<OwnerStatusLine>{{"Up", "Running for 3 hours <now>."},
                                        {"In use", "2 accounts registered."},
                                        {"Payment", "Free for your friends: no price is set."}};
  });
  const std::string body = page.Handle(home)->body;
  const size_t up = body.find("<strong>Up:</strong> Running for 3 hours &lt;now&gt;.");
  const size_t reached = body.find("Reachable directly.");
  const size_t use = body.find("<strong>In use:</strong> 2 accounts registered.");
  const size_t pay = body.find("<strong>Payment:</strong> Free for your friends");
  ASSERT_NE(up, std::string::npos) << body;
  ASSERT_NE(reached, std::string::npos) << body;
  ASSERT_NE(use, std::string::npos) << body;
  ASSERT_NE(pay, std::string::npos) << body;
  EXPECT_LT(up, reached);
  EXPECT_LT(reached, use);
  EXPECT_LT(use, pay);
}

TEST(NodeHomePageTest, EveryPageHasItsOwnToken) {
  EXPECT_NE(NodeHomePage().Token(), NodeHomePage().Token());
  EXPECT_GE(NodeHomePage().Token().size(), 32u);
}

// HN005: a running node shows its claim code until claimed, then its owner by the start and end of the id.
TEST(NodeHomePageTest, ARunningNodeShowsItsClaimCodeThenItsOwner) {
  NodeHomePage page;
  page.SetRunning("QmPeer", KeptPinPlace{});
  EXPECT_EQ(page.Handle(Get())->body.find("Make it yours"), std::string::npos) << "no claim wired: no section";

  std::optional<NodeHomePage::ClaimCodes> code = NodeHomePage::ClaimCodes{"pp-node-claim-v1:<code>", ""};
  std::optional<std::string> owner;
  page.SetClaim([&code] { return code; }, [&owner] { return owner; });
  const auto unclaimed = page.Handle(Get());
  EXPECT_NE(unclaimed->body.find("Make it yours"), std::string::npos);
  EXPECT_NE(unclaimed->body.find("pp-node-claim-v1:&lt;code&gt;"), std::string::npos) << "escaped";
  EXPECT_EQ(unclaimed->body.find("<svg"), std::string::npos) << "no QR form: no QR";

  code->qr = "pp-node-claim-v1:qr";
  const auto scan = page.Handle(Get());
  EXPECT_NE(scan->body.find("<svg"), std::string::npos);
  EXPECT_NE(scan->body.find("Scan this"), std::string::npos);
  EXPECT_NE(scan->body.find("pp-node-claim-v1:&lt;code&gt;"), std::string::npos) << "the text form beside it";

  owner = "account:abcdefghijklmnopqrstuvwxyz";
  const auto claimed = page.Handle(Get());
  EXPECT_EQ(claimed->body.find("pp-node-claim-v1"), std::string::npos) << "no code once claimed";
  EXPECT_NE(claimed->body.find("Claimed by <code>account:abcdef…uvwxyz</code>"), std::string::npos);
}

// The QR is the code's modules, one square each, inside a 4-module border; none for text past a QR's capacity.
TEST(NodeHomePageTest, AQrCodeDrawsEachDarkModule) {
  const std::string text = "pp-node-claim-v1:eyJwZWVyX2lkIjoiUW1kN3hrNkNvRXl1NG9mREV3djV9";
  const auto qr = qrcodegen::QrCode::encodeText(text.c_str(), qrcodegen::QrCode::Ecc::LOW);
  size_t dark = 0;
  for (int y = 0; y < qr.getSize(); ++y) {
    for (int x = 0; x < qr.getSize(); ++x) {
      dark += qr.getModule(x, y) ? 1 : 0;
    }
  }
  const std::string svg = NodeHomePage::QrSvg(text);
  const std::string side = std::to_string(qr.getSize() + 8);
  EXPECT_NE(svg.find("viewBox=\"0 0 " + side + " " + side + "\""), std::string::npos);
  size_t squares = 0;
  for (size_t at = svg.find("h1v1h-1z"); at != std::string::npos; at = svg.find("h1v1h-1z", at + 1)) {
    ++squares;
  }
  EXPECT_EQ(squares, dark);
  EXPECT_EQ(svg.find("M0,0"), std::string::npos) << "the border stays light";

  EXPECT_EQ(NodeHomePage::QrSvg(std::string(4000, 'a')), "") << "past a QR's capacity";
}

TEST(NodeHomePageTest, AnAccountIsShownByItsStartAndEnd) {
  EXPECT_EQ(NodeHomePage::ShortAccount("account:abcdefghijklmnopqrstuvwxyz"), "account:abcdef…uvwxyz");
  EXPECT_EQ(NodeHomePage::ShortAccount("abcdefghijklmnopqrstuvwxyz"), "account:abcdef…uvwxyz");
  EXPECT_EQ(NodeHomePage::ShortAccount("account:short"), "account:short") << "short ids whole";
}

} // namespace
} // namespace pp::node
