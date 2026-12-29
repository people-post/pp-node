#include "app/NodeDhtHelpConfig.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <map>
#include <string>

using pp::node::EnvLookup;
using pp::node::NodeDhtHelpConfig;
using pp::node::NodeDhtHelpLimitsProblem;
using pp::node::ReadNodeDhtHelpConfig;
using namespace ::pp::core;
using pp::mesh::DhtHelpLimits;

namespace {

/** An environment of exactly these variables. */
EnvLookup Env(std::map<std::string, std::string> vars) {
  return [vars = std::move(vars)](const char* name) -> const char* {
    const auto it = vars.find(name);
    return it == vars.end() ? nullptr : it->second.c_str();
  };
}

/** A `node` section with `dht` = `dht`. */
Object NodeWithDht(Object dht) {
  Object node;
  node.set("dht", std::make_shared<Object>(std::move(dht)));
  return node;
}

/** A `node` section with `dht.help_limits.<key>` = `value`. */
Object NodeWithLimit(const char* key, Value value) {
  Object limits;
  limits.set(key, std::move(value));
  Object dht;
  dht.set("help_limits", std::make_shared<Object>(std::move(limits)));
  return NodeWithDht(std::move(dht));
}

constexpr int64_t kMost = INT64_MAX;

} // namespace

// Unset, help follows `capabilities.dht`: a node that takes part helps, one that does not, not. The limits are the
// mesh's starting values.
TEST(NodeDhtHelpConfigTest, UnsetHelpFollowsTheDhtCapability) {
  auto on = ReadNodeDhtHelpConfig(Object{}, Env({}), true);
  ASSERT_TRUE(on) << on.error().message;
  EXPECT_TRUE(on->help);
  auto off = ReadNodeDhtHelpConfig(Object{}, Env({}), false);
  ASSERT_TRUE(off) << off.error().message;
  EXPECT_FALSE(off->help);
  const DhtHelpLimits starting{};
  EXPECT_EQ(on->limits.in_flight, starting.in_flight);
  EXPECT_EQ(on->limits.strangers_per_minute, starting.strangers_per_minute);
  EXPECT_EQ(on->limits.asker_per_minute, starting.asker_per_minute);
}

// The file turns it off (or on); the environment wins over the file.
TEST(NodeDhtHelpConfigTest, TheFileSetsHelpAndTheEnvironmentWins) {
  Object off;
  off.set("help", false);
  auto file = ReadNodeDhtHelpConfig(NodeWithDht(off), Env({}), true);
  ASSERT_TRUE(file) << file.error().message;
  EXPECT_FALSE(file->help);
  auto env = ReadNodeDhtHelpConfig(NodeWithDht(off), Env({{"PP_NODE_DHT_HELP", "true"}}), true);
  ASSERT_TRUE(env) << env.error().message;
  EXPECT_TRUE(env->help);
  auto empty = ReadNodeDhtHelpConfig(NodeWithDht(off), Env({{"PP_NODE_DHT_HELP", ""}}), true);
  ASSERT_TRUE(empty) << empty.error().message;
  EXPECT_FALSE(empty->help) << "an empty variable says nothing";
}

TEST(NodeDhtHelpConfigTest, ASettingNotOfItsFormIsRefusedByName) {
  Object bad_help;
  bad_help.set("help", std::string("yes"));
  auto help = ReadNodeDhtHelpConfig(NodeWithDht(bad_help), Env({}), true);
  ASSERT_FALSE(help);
  EXPECT_NE(help.error().message.find("node.dht.help"), std::string::npos) << help.error().message;

  auto env = ReadNodeDhtHelpConfig(Object{}, Env({{"PP_NODE_DHT_HELP", "maybe"}}), true);
  ASSERT_FALSE(env);
  EXPECT_NE(env.error().message.find("PP_NODE_DHT_HELP"), std::string::npos) << env.error().message;

  Object node;
  node.set("dht", std::string("on"));
  auto section = ReadNodeDhtHelpConfig(node, Env({}), true);
  ASSERT_FALSE(section);
  EXPECT_NE(section.error().message.find("node.dht"), std::string::npos) << section.error().message;

  auto negative = ReadNodeDhtHelpConfig(NodeWithLimit("in_flight", int64_t{-1}), Env({}), true);
  ASSERT_FALSE(negative);
  EXPECT_NE(negative.error().message.find("node.dht.help_limits.in_flight"), std::string::npos);

  for (const char* text : {"-1", "1.5", "8x", "9223372036854775808"}) {
    auto parsed = ReadNodeDhtHelpConfig(Object{}, Env({{"PP_NODE_DHT_HELP_IN_FLIGHT", text}}), true);
    ASSERT_FALSE(parsed) << text;
    EXPECT_NE(parsed.error().message.find("PP_NODE_DHT_HELP_IN_FLIGHT"), std::string::npos) << text;
  }
}

// Each limit from the file and from the environment (which wins), at 0 where 0 is allowed and at the most a count
// holds where the order allows it.
TEST(NodeDhtHelpConfigTest, EachLimitIsReadFromTheFileAndTheEnvironment) {
  auto file = ReadNodeDhtHelpConfig(NodeWithLimit("strangers_in_flight", int64_t{2}), Env({}), true);
  ASSERT_TRUE(file) << file.error().message;
  EXPECT_EQ(file->limits.strangers_in_flight, 2u);
  EXPECT_EQ(file->limits.network_in_flight, 2u) << "not above the strangers'";

  // Every limit at the most: the order holds.
  std::map<std::string, std::string> most;
  for (const char* name :
       {"PP_NODE_DHT_HELP_IN_FLIGHT", "PP_NODE_DHT_HELP_PER_MINUTE", "PP_NODE_DHT_HELP_STRANGERS_IN_FLIGHT",
        "PP_NODE_DHT_HELP_STRANGERS_PER_MINUTE", "PP_NODE_DHT_HELP_NETWORK_IN_FLIGHT",
        "PP_NODE_DHT_HELP_ASKER_IN_FLIGHT", "PP_NODE_DHT_HELP_ASKER_PER_MINUTE"}) {
    most[name] = std::to_string(kMost);
  }
  auto env = ReadNodeDhtHelpConfig(NodeWithLimit("in_flight", int64_t{3}), Env(most), true);
  ASSERT_TRUE(env) << env.error().message;
  EXPECT_EQ(env->limits.in_flight, static_cast<size_t>(kMost)) << "the environment wins";
  EXPECT_EQ(env->limits.per_minute, static_cast<size_t>(kMost));
  EXPECT_EQ(env->limits.strangers_in_flight, static_cast<size_t>(kMost));
  EXPECT_EQ(env->limits.strangers_per_minute, static_cast<size_t>(kMost));
  EXPECT_EQ(env->limits.network_in_flight, static_cast<size_t>(kMost));
  EXPECT_EQ(env->limits.asker_in_flight, static_cast<size_t>(kMost));
  EXPECT_EQ(env->limits.asker_per_minute, static_cast<size_t>(kMost));

  auto file_most = ReadNodeDhtHelpConfig(NodeWithLimit("per_minute", kMost), Env({}), true);
  ASSERT_TRUE(file_most) << file_most.error().message;
  EXPECT_EQ(file_most->limits.per_minute, static_cast<size_t>(kMost));
}

// 0 closes the strangers' pool (known askers only) for the strangers' and the network's limits.
TEST(NodeDhtHelpConfigTest, ZeroForStrangersOrANetworkServesKnownAskersOnly) {
  for (const char* key : {"strangers_in_flight", "strangers_per_minute", "network_in_flight"}) {
    auto read = ReadNodeDhtHelpConfig(NodeWithLimit(key, int64_t{0}), Env({}), true);
    ASSERT_TRUE(read) << key << ": " << read.error().message;
  }
  auto strangers = ReadNodeDhtHelpConfig(NodeWithLimit("strangers_in_flight", int64_t{0}), Env({}), true);
  ASSERT_TRUE(strangers);
  EXPECT_EQ(strangers->limits.strangers_in_flight, 0u);
  EXPECT_EQ(strangers->limits.network_in_flight, 0u) << "the network's share follows the pool it is in";
}

// 0 for the helper's or an asker's limit is refused: to stop helping, help is set false.
TEST(NodeDhtHelpConfigTest, ZeroForTheHelpersOrAnAskersLimitIsRefused) {
  for (const char* key : {"in_flight", "per_minute", "asker_in_flight", "asker_per_minute"}) {
    auto read = ReadNodeDhtHelpConfig(NodeWithLimit(key, int64_t{0}), Env({}), true);
    ASSERT_FALSE(read) << key;
    EXPECT_NE(read.error().message.find(key), std::string::npos) << read.error().message;
  }
  auto helper = ReadNodeDhtHelpConfig(NodeWithLimit("in_flight", int64_t{0}), Env({}), true);
  ASSERT_FALSE(helper);
  EXPECT_NE(helper.error().message.find("node.dht.help"), std::string::npos) << "says how to stop helping";
}

// A set out of order is refused, naming the limits: strangers above the helper's, a network above the strangers',
// an asker above the helper's.
TEST(NodeDhtHelpConfigTest, ASetOutOfOrderIsRefused) {
  DhtHelpLimits l;
  EXPECT_EQ(NodeDhtHelpLimitsProblem(l), "") << "the mesh's starting values are in order";

  l = {};
  l.strangers_in_flight = l.in_flight + 1;
  EXPECT_NE(NodeDhtHelpLimitsProblem(l).find("strangers_in_flight"), std::string::npos);
  l = {};
  l.strangers_per_minute = l.per_minute + 1;
  EXPECT_NE(NodeDhtHelpLimitsProblem(l).find("strangers_per_minute"), std::string::npos);
  l = {};
  l.network_in_flight = l.strangers_in_flight + 1;
  EXPECT_NE(NodeDhtHelpLimitsProblem(l).find("network_in_flight"), std::string::npos);
  l = {};
  l.asker_in_flight = l.in_flight + 1;
  EXPECT_NE(NodeDhtHelpLimitsProblem(l).find("asker_in_flight"), std::string::npos);
  l = {};
  l.asker_per_minute = l.per_minute + 1;
  EXPECT_NE(NodeDhtHelpLimitsProblem(l).find("asker_per_minute"), std::string::npos);

  // As read: a file whose strangers' pool is above the helper's is not loaded.
  Object limits;
  limits.set("in_flight", int64_t{2});
  limits.set("strangers_in_flight", int64_t{3});
  Object dht;
  dht.set("help_limits", std::make_shared<Object>(std::move(limits)));
  auto read = ReadNodeDhtHelpConfig(NodeWithDht(std::move(dht)), Env({}), true);
  ASSERT_FALSE(read);
  EXPECT_NE(read.error().message.find("strangers_in_flight"), std::string::npos) << read.error().message;
}

// An unset limit is lowered to fit under one the operator lowered; one that is set and does not fit is refused.
TEST(NodeDhtHelpConfigTest, AnUnsetLimitIsLoweredToFitASetOneIsNot) {
  auto lowered = ReadNodeDhtHelpConfig(NodeWithLimit("in_flight", int64_t{1}), Env({}), true);
  ASSERT_TRUE(lowered) << lowered.error().message;
  EXPECT_EQ(lowered->limits.in_flight, 1u);
  EXPECT_EQ(lowered->limits.strangers_in_flight, 1u);
  EXPECT_EQ(lowered->limits.network_in_flight, 1u);
  EXPECT_EQ(lowered->limits.asker_in_flight, 1u);
  EXPECT_EQ(lowered->limits.per_minute, DhtHelpLimits{}.per_minute) << "the others keep the mesh's values";

  auto set = ReadNodeDhtHelpConfig(NodeWithLimit("in_flight", int64_t{1}),
                                   Env({{"PP_NODE_DHT_HELP_NETWORK_IN_FLIGHT", "2"}}), true);
  ASSERT_FALSE(set);
  EXPECT_NE(set.error().message.find("network_in_flight"), std::string::npos) << set.error().message;
}
