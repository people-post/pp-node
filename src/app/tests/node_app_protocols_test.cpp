#include "app/NodeAppProtocols.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

// projects/node-services SV007: the ledger and relay roles each set their protocols; the node advertises the union, so
// one never withdraws the other's (MeshHost::SetAppProtocols replaces the whole list).
TEST(NodeAppProtocolsTest, EachOwnerSetsItsOwnAndTheUnionIsApplied) {
  std::vector<std::vector<std::string>> applied;
  pp::node::NodeAppProtocols protocols([&](std::vector<std::string> all) { applied.push_back(std::move(all)); });
  const auto ledger = protocols.For("ledger");
  const auto relay = protocols.For("relay");

  ledger({"/pp/ledger/b", "/pp/ledger/a"});
  relay({"/pp/rpc/relay/1.0.0"});
  EXPECT_EQ(protocols.All(), (std::vector<std::string>{"/pp/ledger/a", "/pp/ledger/b", "/pp/rpc/relay/1.0.0"}));

  ledger({}); // the ledger stops listening: the relay's stays
  EXPECT_EQ(protocols.All(), (std::vector<std::string>{"/pp/rpc/relay/1.0.0"}));
  ASSERT_EQ(applied.size(), 3u);
  EXPECT_EQ(applied.back(), protocols.All());
}

TEST(NodeAppProtocolsTest, ASetterOutlivesTheCombiner) {
  pp::node::NodeAppProtocols::Setter late;
  {
    pp::node::NodeAppProtocols protocols([](std::vector<std::string>) {});
    late = protocols.For("ledger");
  }
  late({}); // a role stopping after the node let go of the combiner: harmless
  SUCCEED();
}
