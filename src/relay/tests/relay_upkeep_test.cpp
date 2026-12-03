#include "node/relay/Periodic.h"
#include "node/relay/RelayCalls.h"

#include "common/metrics/MetricsRegistry.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#include "node/Names.h"

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

using namespace pp::node;
using namespace std::chrono_literals;

// The relay's and the mailbox's upkeep: a task every interval on a thread of its own, until Stop.
TEST(RelayPeriodicTest, RunsItsTaskUntilStopped) {
  std::atomic<int> runs{0};
  relay::Periodic periodic;
  periodic.Start(5ms, [&] { ++runs; });
  const auto deadline = std::chrono::steady_clock::now() + 2s;
  while (runs.load() < 3 && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(1ms);
  }
  periodic.Stop();
  const int stopped = runs.load();
  EXPECT_GE(stopped, 3);
  std::this_thread::sleep_for(20ms);
  EXPECT_EQ(runs.load(), stopped) << "nothing after Stop";
  periodic.Stop(); // idempotent
}

// /metrics: every answered call counts by its op (one served, else "unknown") and its outcome.
TEST(RelayCallMetricsTest, EachAnsweredCallIsCountedByOpAndOutcome) {
  relay::RelayCallRouter router;
  router.Add("ok_call", [](const std::string&, const Object&) { return relay::RelayAnswer{}; });
  auto& ok = MetricsRegistry::Global().Counter("pp_relay_calls_total", "", {{"op", "ok_call"}, {"outcome", "ok"}});
  auto& unknown =
      MetricsRegistry::Global().Counter("pp_relay_calls_total", "", {{"op", "unknown"}, {"outcome", "refused"}});
  const uint64_t ok_before = ok.Value();
  const uint64_t unknown_before = unknown.Value();
  const std::string served = R"({"op":"ok_call","body":{}})";
  const std::string other = R"({"op":"some_new_call","body":{}})";
  router.Route("QmPeer", {served.begin(), served.end()});
  router.Route("QmPeer", {other.begin(), other.end()});
  EXPECT_EQ(ok.Value(), ok_before + 1);
  EXPECT_EQ(unknown.Value(), unknown_before + 1) << "an op it does not serve never becomes a label";
}
