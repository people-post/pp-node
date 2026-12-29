#include "node/store/StoreReachHint.h"

#include <gtest/gtest.h>

#include <string>

namespace pp::node::store {
namespace {

StoreUsage Filled(const std::string& reachability_json) {
  StoreUsage usage;
  usage.reach = "stale";
  usage.reach_checked_at = 99;
  FillReachHint(usage, reachability_json);
  return usage;
}

TEST(StoreReachHintTest, ADirectOrMappedPathIsDirectWithItsEvidenceTime) {
  for (const char* path : {"direct", "mapped"}) {
    const StoreUsage usage =
        Filled(std::string(R"({"status":"done","path":")") + path + R"(","evidence_at_ms":1700000000000})");
    EXPECT_EQ(usage.reach, "direct") << path;
    EXPECT_EQ(usage.reach_checked_at, 1'700'000'000'000) << path;
  }
}

TEST(StoreReachHintTest, ARelayedPathIsPunchOnly) {
  const StoreUsage usage = Filled(R"({"status":"done","path":"relayed","evidence_at_ms":0,"relays":["QmP"]})");
  EXPECT_EQ(usage.reach, "punch_only");
  EXPECT_EQ(usage.reach_checked_at, 0);
}

TEST(StoreReachHintTest, AnythingElseIsUnknownAndNeverChecked) {
  for (const char* json : {R"({"status":"done","path":"unreachable","evidence_at_ms":5})",
                           R"({"status":"checking","path":"unknown"})", R"({"status":"idle"})", "{}", "", "not json"}) {
    const StoreUsage usage = Filled(json);
    EXPECT_EQ(usage.reach, "unknown") << json;
    EXPECT_EQ(usage.reach_checked_at, 0) << json;
  }
}

// Each call reads the mesh's verdict as it is then (DESIGN § 7): a first climb's unreachable turns relayed once the
// node parks on a public node, and the very next call says so.
TEST(StoreReachHintTest, EachCallFollowsTheVerdictAsItChanges) {
  EXPECT_EQ(Filled(R"({"status":"checking","path":"unknown"})").reach, "unknown");
  EXPECT_EQ(Filled(R"({"status":"done","path":"unreachable"})").reach, "unknown");
  EXPECT_EQ(Filled(R"({"status":"done","path":"relayed","relays":["QmP"]})").reach, "punch_only");
}

} // namespace
} // namespace pp::node::store
