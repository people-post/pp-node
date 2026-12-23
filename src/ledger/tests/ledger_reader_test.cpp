// Reading a ledger network from the node (projects/relay-payment RP003): its cards from a folder, by network, and the
// chain reader's refusals before it reads anything.

#include "node/ledger/CheckedLedger.h"
#include "node/ledger/LedgerReader.h"

#include "ledger/client/NetworkCard.h"

#include "common/metrics/MetricsRegistry.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "node/Names.h"

using namespace ::pp::core;
using namespace pp::node;
using namespace pp::node::ledger;
namespace fs = std::filesystem;

namespace {

class NetworkCardsTest : public ::testing::Test {
protected:
  void SetUp() override { fs::create_directories(dir_); }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  void Write(const std::string& name, const std::string& text) { std::ofstream(dir_ / name, std::ios::binary) << text; }
  void WriteCard(const std::string& name, const std::string& network, const char genesis, const std::string& node) {
    ::pp::ledger::NetworkCard card;
    card.networkId = network;
    card.genesisHash = std::string(32, genesis);
    card.nodes = {node};
    Write(name, card.toJson());
  }

  fs::path dir_ = fs::temp_directory_path() /
                  ("pp-ledger-cards-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
};

const std::string kNodeA = "/dns4/a.example.org/udp/8519/adp/2/p2p/12D3KooWA";
const std::string kNodeB = "/dns4/b.example.org/udp/8519/adp/2/p2p/12D3KooWB";

TEST_F(NetworkCardsTest, EachCardIsReadByItsNetworkAndOtherFilesAreSaidAndSkipped) {
  WriteCard("one.json", "pp-one", 'a', kNodeA);
  WriteCard("two.json", "pp-two", 'b', kNodeB);
  Write("broken.json", "{\"format\": \"something-else\"}");
  Write("README.txt", "not a card, not read");
  std::vector<std::string> problems;
  const auto cards = ReadNetworkCards(dir_.string(), &problems);
  ASSERT_EQ(cards.size(), 2u);
  EXPECT_EQ(cards.at("pp-one").genesis_hash, std::string(32, 'a'));
  EXPECT_EQ(cards.at("pp-one").nodes, std::vector<std::string>{kNodeA});
  EXPECT_EQ(cards.at("pp-two").network_id, "pp-two");
  ASSERT_EQ(problems.size(), 1u);
  EXPECT_NE(problems[0].find("broken.json"), std::string::npos);
}

TEST_F(NetworkCardsTest, TwoCardsForOneNetworkAgreeOnItsGenesisOrNeitherIsUsed) {
  WriteCard("one-a.json", "pp-one", 'a', kNodeA); // read in file-name order
  WriteCard("one-b.json", "pp-one", 'a', kNodeB);
  auto cards = ReadNetworkCards(dir_.string(), nullptr);
  ASSERT_EQ(cards.size(), 1u);
  EXPECT_EQ(cards.at("pp-one").nodes, (std::vector<std::string>{kNodeA, kNodeB}));

  WriteCard("one-c.json", "pp-one", 'c', kNodeB);
  std::vector<std::string> problems;
  cards = ReadNetworkCards(dir_.string(), &problems);
  EXPECT_TRUE(cards.empty());
  ASSERT_EQ(problems.size(), 1u);
  EXPECT_NE(problems[0].find("different genesis"), std::string::npos);
}

TEST_F(NetworkCardsTest, NoFolderNoCards) {
  EXPECT_TRUE(ReadNetworkCards((dir_ / "missing").string(), nullptr).empty());
  EXPECT_TRUE(ReadNetworkCards("", nullptr).empty());
}

TEST(GenesisFromHexTest, SixtyFourHexDigitsOnly) {
  EXPECT_EQ(GenesisFromHex(std::string(64, 'f')), std::string(32, '\xff'));
  EXPECT_EQ(GenesisFromHex("0A" + std::string(62, '0'))->at(0), '\x0a');
  EXPECT_FALSE(GenesisFromHex(std::string(62, '0')));
  EXPECT_FALSE(GenesisFromHex(std::string(63, '0') + "g"));
}

TEST(CheckedLedgerOpenTest, ItNeedsANodeAndAStartedMesh) {
  mesh::MeshHost mesh{mesh::MeshExecutors{}, MetricsRegistry::Global()};
  NetworkCardInfo card{.network_id = "pp-test-net", .genesis_hash = std::string(32, 'G'), .nodes = {}};
  EXPECT_FALSE(static_cast<bool>(CheckedLedger::Open(mesh, card)));
  card.nodes = {kNodeA};
  auto stopped = CheckedLedger::Open(mesh, card);
  ASSERT_FALSE(static_cast<bool>(stopped));
  EXPECT_NE(stopped.error().message.find("not started"), std::string::npos);
}

} // namespace
