#include "app/NodeParties.h"
#include "app/NodeReach.h"

#include "common/ValueJson.h"
#include "mesh/reachability/dial_back/DialBackTypes.h"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace pp::node {
namespace {

constexpr char kHelper[] = "/ip4/203.0.113.10/udp/443/adp/2/p2p/QmZyhSEd95N31Az5Fvr9ZJ9Ugarzy5B1pbFfuUXtxEC9Cv";

NodeOutward Outward(bool listed, NodeOutward::HelpersFrom from, std::vector<std::string> helpers) {
  NodeOutward outward;
  outward.listed = listed;
  outward.helpers_from = from;
  outward.helpers = std::move(helpers);
  return outward;
}

mesh::MeshParty Party(std::string peer_id, std::string address, uint32_t by_us, uint32_t by_them) {
  mesh::MeshParty party;
  party.peer_id = std::move(peer_id);
  party.address = std::move(address);
  party.links_opened_by_us = by_us;
  party.links_opened_by_them = by_them;
  party.count = by_us + by_them;
  party.last_at_ms = 1'000;
  return party;
}

bool HasKind(const NodePartiesView& view, const std::string& kind) {
  for (const NodeParty& party : view.parties) {
    if (party.kind == kind) {
      return true;
    }
  }
  return false;
}

// HN010: the kind line says what the two settings decide.
TEST(NodePartiesTest, TheKindLineFollowsTheTwoSettings) {
  NodePartiesInput in;
  in.outward = Outward(true, NodeOutward::HelpersFrom::Default, {kHelper});
  EXPECT_NE(NodePartiesFor(in).kind_line.find("the organisation's, the default"), std::string::npos);
  EXPECT_NE(NodePartiesFor(in).kind_line.find("Anyone can find this node"), std::string::npos);

  in.outward = Outward(true, NodeOutward::HelpersFrom::Set, {kHelper});
  EXPECT_NE(NodePartiesFor(in).kind_line.find("the public nodes you named"), std::string::npos);

  in.outward = Outward(false, NodeOutward::HelpersFrom::Default, {kHelper});
  const std::string unlisted = NodePartiesFor(in).kind_line;
  EXPECT_NE(unlisted.find("not in the directory"), std::string::npos);
  EXPECT_NE(unlisted.find("can read its address there"), std::string::npos) << "not announced, but not secret";

  in.outward = Outward(true, NodeOutward::HelpersFrom::None, {});
  EXPECT_NE(NodePartiesFor(in).kind_line.find("only at its own address"), std::string::npos);
}

// HN010: a private node's line is built from the parties it opens, then what it gives up.
TEST(NodePartiesTest, APrivateNodeNamesOnlyWhatItOpens) {
  NodePartiesInput in;
  in.outward = Outward(false, NodeOutward::HelpersFrom::None, {});
  EXPECT_NE(NodePartiesFor(in).kind_line.find("It contacts nobody on its own. It gives up"), std::string::npos);

  in.mapping = "nat_pmp";
  in.mapping_address = "/ip4/198.51.100.7/udp/4001/adp/2";
  const NodePartiesView mapped = NodePartiesFor(in);
  EXPECT_NE(mapped.kind_line.find("apart from your router."), std::string::npos);
  ASSERT_TRUE(HasKind(mapped, "router"));

  in.payment_networks = {"testnet"};
  const NodePartiesView paid = NodePartiesFor(in);
  EXPECT_NE(paid.kind_line.find("except the payment network testnet, which you named, and your router."),
            std::string::npos);
}

// HN010: each helper is a row, contacted or not; a party of the mesh's that is a helper is that row.
TEST(NodePartiesTest, EachHelperIsARowContactedOrNot) {
  NodePartiesInput in;
  in.outward = Outward(true, NodeOutward::HelpersFrom::Default, {kHelper});
  NodePartiesView view = NodePartiesFor(in);
  ASSERT_EQ(view.parties.size(), 1u);
  EXPECT_EQ(view.parties[0].kind, "helper");
  EXPECT_EQ(view.parties[0].who, "203.0.113.10");
  EXPECT_NE(view.parties[0].note.find("not contacted"), std::string::npos);

  const std::vector<std::string> ids = HelperPeerIds(in.outward);
  ASSERT_EQ(ids.size(), 1u);
  mesh::MeshParty seen = Party(ids[0], "203.0.113.10:443", 3, 0);
  seen.asked["relay"] = 2;
  seen.asked["reach_probe"] = 1;
  in.mesh = {seen};
  view = NodePartiesFor(in);
  ASSERT_EQ(view.parties.size(), 1u) << "the helper's mesh party is its row, not a second one";
  EXPECT_EQ(view.parties[0].count_today.value_or(0), 3u);
  EXPECT_NE(view.parties[0].note.find("the reach check and parking and relayed dials"), std::string::npos);
}

// HN010: apps of the people it serves are a count; callers are peers that opened links more than once; the ten most
// frequent are shown.
TEST(NodePartiesTest, AppsAreACountAndCallersAreCapped) {
  NodePartiesInput in;
  in.outward = Outward(false, NodeOutward::HelpersFrom::None, {});
  in.accounts = 3;
  mesh::MeshParty app = Party("app", "198.51.100.20:5000", 0, 4);
  app.opened["/pp-relay/mailbox/1.0.0"] = 4;
  in.mesh.push_back(app);
  mesh::MeshParty ledger = Party("ledger", "198.51.100.21:5000", 2, 2);
  ledger.opened["/pp-ledger/rpc/1.0.0"] = 2;
  in.mesh.push_back(ledger);
  for (int i = 0; i < 12; ++i) {
    in.mesh.push_back(Party("caller" + std::to_string(i), "203.0.113." + std::to_string(20 + i) + ":443", 0, 5));
  }
  in.mesh.push_back(Party("once", "203.0.113.99:443", 0, 1));
  const NodePartiesView view = NodePartiesFor(in);
  EXPECT_TRUE(HasKind(view, "accounts"));
  EXPECT_TRUE(HasKind(view, "ledger"));
  int callers = 0;
  for (const NodeParty& party : view.parties) {
    if (party.kind == "accounts") {
      EXPECT_EQ(party.who, "3 accounts' apps");
    }
    if (party.kind == "caller") {
      ++callers;
      EXPECT_EQ(party.for_what, "nothing this node offers");
    }
  }
  EXPECT_EQ(callers, 10);
  EXPECT_EQ(view.more, 3u) << "two beyond the ten, and one that came once";
  EXPECT_NE(view.kind_line.find("except the ledger network, which you named"), std::string::npos);
}

// HN009/HN010: `/status` says where each setting came from, and the rows.
TEST(NodePartiesTest, TheStatusSaysWhereEachSettingCameFrom) {
  NodePartiesInput in;
  in.outward = Outward(true, NodeOutward::HelpersFrom::Set, {kHelper});
  in.outward.listed_set = true;
  in.directory = UrlHost("https://directory.example.org/api/relay/v1");
  EXPECT_EQ(in.directory, "directory.example.org");
  Object status;
  AddNodeParties(status, in.outward, NodePartiesFor(in));
  const std::string json = DumpJson(status);
  EXPECT_NE(json.find(R"("helpers":{"source":"set","nodes":[)"), std::string::npos) << json;
  EXPECT_NE(json.find(R"("listed":{"value":true,"source":"set"})"), std::string::npos) << json;
  EXPECT_NE(json.find(R"("kind":"directory")"), std::string::npos) << json;
  const std::string text = NodePartiesText(status);
  EXPECT_NE(text.find("directory at directory.example.org: lists this node"), std::string::npos) << text;
}

// A row the mesh saw says which way the links went and what each side asked for (a seed dialling for a reach check
// reads `opened: {reach_probe: …}`), in /status and in the shell.
TEST(NodePartiesTest, ARowSaysWhoAskedForWhat) {
  NodePartiesInput in;
  in.outward = Outward(false, NodeOutward::HelpersFrom::None, {});
  mesh::MeshParty seed = Party("seed", "203.0.113.20:443", 0, 14);
  seed.opened[mesh::kDialBackProtocolId] = 7;
  seed.asked["lookup"] = 1;
  in.mesh = {seed};
  const NodePartiesView view = NodePartiesFor(in);
  ASSERT_EQ(view.parties.size(), 1u);
  EXPECT_EQ(view.parties[0].links_by_them, 14u);
  EXPECT_EQ(view.parties[0].asked.at("lookup"), 1u);
  Object status;
  AddNodeParties(status, in.outward, view);
  const std::string json = DumpJson(status);
  EXPECT_NE(json.find(R"("links":{"by_node":0,"by_them":14})"), std::string::npos) << json;
  EXPECT_NE(json.find(R"("asked":{"lookup":1})"), std::string::npos) << json;
  EXPECT_NE(json.find(R"("opened":{"reach_probe":7})"), std::string::npos) << json;
  const std::string text = NodePartiesText(status);
  EXPECT_NE(text.find("links opened by this node 0, by them 14; this node asked: lookup 1; they opened: reach_probe 7"),
            std::string::npos)
      << text;
}

TEST(NodePartiesTest, PortsFromEachAddressForm) {
  EXPECT_EQ(AddressPort("/ip4/198.51.100.7/udp/4001/adp/2"), 4001);
  EXPECT_EQ(AddressPort("198.51.100.7:4001"), 4001);
  EXPECT_EQ(AddressPort("[2001:db8::1]:4001"), 4001);
  EXPECT_EQ(AddressPort("2001:db8::1"), 0);
  EXPECT_EQ(AddressPort(""), 0);
}

// HN010: reach without helpers, a configured address's basis, and a router's port.
TEST(NodePartiesTest, ReachWordsForANodeWithoutHelpers) {
  ReachFacts nobody;
  nobody.path = "unknown";
  nobody.reason = "no_inbound_seen";
  const ReachWords not_known = ReachWordsFor(nobody);
  EXPECT_EQ(not_known.answer, "not_known");
  EXPECT_EQ(not_known.to_try, "Open the app from a phone off your Wi-Fi.");

  ReachFacts configured;
  configured.path = "direct";
  configured.basis = "configured";
  EXPECT_NE(ReachWordsFor(configured).reason.find("not reached from outside yet"), std::string::npos);
  configured.evidence_at_ms = 1'766'000'000'000;
  EXPECT_NE(ReachWordsFor(configured).reason.find("last reached from outside at 2025-"), std::string::npos);

  ReachFacts mapped;
  mapped.path = "unknown";
  mapped.mapping = "upnp";
  mapped.unverified_mapping = "/ip4/198.51.100.7/udp/4001/adp/2";
  const std::string router = ReachWordsFor(mapped).router;
  EXPECT_NE(router.find("port 4001 open for this node (UPnP); mapped, not checked"), std::string::npos) << router;
}

} // namespace
} // namespace pp::node
