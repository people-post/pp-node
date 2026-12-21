#include "app/NodeParties.h"

#include <algorithm>
#include <cctype>
#include <set>

namespace pp::node {
namespace {

constexpr size_t kOthersShown = 10;
/** The mesh's own work (MeshPartyPurpose): anything else a peer opens is a service of the node's. */
const std::set<std::string> kMeshPurposes = {"lookup", "directory", "reach_probe", "punch", "relay"};

bool IsLedgerProtocol(const std::string& id) {
  return id.rfind("/pp-ledger/", 0) == 0;
}

/** "lookups", "the reach check", …; a product's protocol as it is. */
std::string PurposeWords(const std::string& purpose) {
  if (purpose == "lookup") {
    return "lookups";
  }
  if (purpose == "directory") {
    return "directory reads";
  }
  if (purpose == "reach_probe") {
    return "the reach check";
  }
  if (purpose == "punch") {
    return "introductions";
  }
  if (purpose == "relay") {
    return "parking and relayed dials";
  }
  if (purpose == "media_relay") {
    return "call media";
  }
  if (purpose == "dht") {
    return "the DHT";
  }
  return purpose;
}

std::string JoinWords(const std::vector<std::string>& words) {
  std::string out;
  for (size_t i = 0; i < words.size(); ++i) {
    out += i == 0 ? "" : (i + 1 == words.size() ? " and " : ", ");
    out += words[i];
  }
  return out;
}

/** "a" from "/ip4/a/udp/…" (or "/ip6/", "/dns4/"), from "a:4001" and "[v6]:4001"; the address as it is otherwise. */
std::string AddressHost(const std::string& address) {
  if (!address.empty() && address[0] == '/') {
    const size_t second = address.find('/', 1);
    if (second == std::string::npos) {
      return address;
    }
    const size_t third = address.find('/', second + 1);
    return address.substr(second + 1, third == std::string::npos ? std::string::npos : third - second - 1);
  }
  if (!address.empty() && address[0] == '[') {
    const size_t close = address.find(']');
    return close == std::string::npos ? address : address.substr(0, close + 1);
  }
  const size_t colon = address.find(':');
  return colon != std::string::npos && address.find(':', colon + 1) == std::string::npos ? address.substr(0, colon)
                                                                                         : address;
}

std::string OpenedBy(uint32_t by_us, uint32_t by_them) {
  if (by_us > 0 && by_them > 0) {
    return "both";
  }
  return by_them > 0 ? "them" : "node";
}

/** "12 times", "once". */
std::string Times(uint64_t n) {
  return n == 1 ? "once" : std::to_string(n) + " times";
}

/** What this node asked of a party, or the party opened here, as purposes. */
std::vector<std::string> Purposes(const mesh::MeshParty& party) {
  std::vector<std::string> out;
  for (const auto& [purpose, count] : party.asked) {
    if (count > 0) {
      out.push_back(PurposeWords(purpose));
    }
  }
  for (const auto& [protocol, count] : party.opened) {
    const std::string words = PurposeWords(mesh::MeshPartyPurpose(protocol));
    if (count > 0 && std::find(out.begin(), out.end(), words) == out.end()) {
      out.push_back(words);
    }
  }
  return out;
}

/** A peer that opened a service of the node's here, or that this node opened one to: an app of someone it serves. */
bool UsesAService(const mesh::MeshParty& party) {
  for (const auto& [protocol, count] : party.opened) {
    if (count > 0 && !IsLedgerProtocol(protocol) && kMeshPurposes.count(mesh::MeshPartyPurpose(protocol)) == 0) {
      return true;
    }
  }
  for (const auto& [purpose, count] : party.asked) {
    if (count > 0 && !IsLedgerProtocol(purpose) && kMeshPurposes.count(purpose) == 0) {
      return true;
    }
  }
  return false;
}

bool IsLedgerPeer(const mesh::MeshParty& party) {
  for (const auto& [protocol, count] : party.opened) {
    if (count > 0 && IsLedgerProtocol(protocol)) {
      return true;
    }
  }
  for (const auto& [purpose, count] : party.asked) {
    if (count > 0 && IsLedgerProtocol(purpose)) {
      return true;
    }
  }
  return false;
}

/** Adds what the mesh saw of `party` to `row`: links each way, and channels each way by purpose. */
void AddSeen(NodeParty& row, const mesh::MeshParty& party) {
  row.links_by_node += party.links_opened_by_us;
  row.links_by_them += party.links_opened_by_them;
  for (const auto& [purpose, count] : party.asked) {
    row.asked[purpose] += count;
  }
  for (const auto& [protocol, count] : party.opened) {
    row.opened[mesh::MeshPartyPurpose(protocol)] += count;
  }
}

/** "the payment network a and the ledger network": the parties the node opens on its own besides its helpers. */
std::vector<std::string> OwnContacts(const std::vector<NodeParty>& parties) {
  std::vector<std::string> out;
  bool ledger = false;
  for (const NodeParty& party : parties) {
    if (party.kind == "payment_network") {
      out.push_back("the payment network " + party.who);
    } else if (party.kind == "ledger" && party.opened_by != "them" && !ledger) {
      ledger = true;
      out.push_back("the ledger network");
    }
  }
  return out;
}

std::string KindLine(const NodeOutward& outward, const std::vector<NodeParty>& parties) {
  const bool helpers = !outward.helpers.empty();
  const std::string uses = outward.helpers_from == NodeOutward::HelpersFrom::Set
                               ? "It uses the public nodes you named"
                               : "It uses public nodes (the organisation's, the default)";
  const std::string uses_tail =
      " to check that it can be reached, and to stay reachable through them when it can't "
      "be dialled.";
  const std::string not_secret = "anyone who can read the card of someone it serves can read its address there.";
  if (outward.listed && helpers) {
    return "Anyone can find this node in the directory. " + uses + uses_tail;
  }
  if (outward.listed) {
    return "Anyone can find this node in the directory. It uses no public node: it can be reached only at its own "
           "address.";
  }
  if (helpers) {
    return "This node is not in the directory and announces itself to nobody. The people it serves find it from "
           "their link or card, and " +
           not_secret + " " + uses + uses_tail;
  }
  std::string line = "It is not listed and uses no public node. ";
  const bool router =
      std::any_of(parties.begin(), parties.end(), [](const NodeParty& p) { return p.kind == "router"; });
  const std::vector<std::string> own = OwnContacts(parties);
  if (own.empty()) {
    line += router ? "It contacts nobody on its own apart from your router. " : "It contacts nobody on its own. ";
  } else {
    line += "It contacts nobody on its own except " + JoinWords(own) + ", which you named" +
            (router ? ", and your router. " : ". ");
  }
  line +=
      "It gives up: being reached behind a router without a forward or a mapping; being found again when its "
      "address changes, unless it has a name that stays; being found in the directory by people it doesn't "
      "serve; and a second check on its reach from outside. It is not secret: " +
      not_secret;
  return line;
}

/** "reach_probe 7, lookup 2" for a purpose → channels object; empty when none. */
std::string ByPurpose(const Object* counts) {
  std::string out;
  if (counts == nullptr) {
    return out;
  }
  for (const auto& [purpose, value] : counts->entries()) {
    const int64_t* count = std::get_if<int64_t>(&value);
    out += (out.empty() ? "" : ", ") + purpose + " " + (count != nullptr ? std::to_string(*count) : std::string("?"));
  }
  return out;
}

/** The line under a row in the shell: the links each way, what this node asked, what they opened here. */
std::string PartyDetail(const Object& row) {
  std::vector<std::string> parts;
  if (const Object* links = row.getObject("links")) {
    parts.push_back("links opened by this node " + std::to_string(links->getIf<int64_t>("by_node").value_or(0)) +
                    ", by them " + std::to_string(links->getIf<int64_t>("by_them").value_or(0)));
  }
  if (const std::string asked = ByPurpose(row.getObject("asked")); !asked.empty()) {
    parts.push_back("this node asked: " + asked);
  }
  if (const std::string opened = ByPurpose(row.getObject("opened")); !opened.empty()) {
    parts.push_back("they opened: " + opened);
  }
  std::string out;
  for (const std::string& part : parts) {
    out += (out.empty() ? "    " : "; ") + part;
  }
  return out.empty() ? out : out + "\n";
}

} // namespace

std::string UrlHost(const std::string& url) {
  const size_t scheme = url.find("://");
  const size_t start = scheme == std::string::npos ? 0 : scheme + 3;
  const size_t end = url.find_first_of("/?#", start);
  return url.substr(start, end == std::string::npos ? std::string::npos : end - start);
}

int AddressPort(const std::string& address) {
  std::string digits;
  for (const char* proto : {"/udp/", "/tcp/"}) {
    const size_t at = address.find(proto);
    if (at != std::string::npos) {
      const size_t start = at + 5;
      digits = address.substr(start, address.find('/', start) - start);
      break;
    }
  }
  if (digits.empty() && !address.empty() && address[0] != '/') {
    if (address[0] == '[') {
      const size_t close = address.find("]:");
      digits = close == std::string::npos ? std::string() : address.substr(close + 2);
    } else if (const size_t colon = address.find(':');
               colon != std::string::npos && address.find(':', colon + 1) == std::string::npos) {
      digits = address.substr(colon + 1);
    }
  }
  if (digits.empty() || digits.size() > 5 ||
      !std::all_of(digits.begin(), digits.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
    return 0;
  }
  const int port = std::stoi(digits);
  return port > 0 && port <= 65535 ? port : 0;
}

std::string MappingProtocolWords(const std::string& key) {
  if (key == "upnp") {
    return "UPnP";
  }
  if (key == "nat_pmp") {
    return "NAT-PMP";
  }
  if (key == "pcp") {
    return "PCP";
  }
  return key;
}

NodePartiesView NodePartiesFor(const NodePartiesInput& in) {
  NodePartiesView view;
  const std::vector<std::string> helper_ids = HelperPeerIds(in.outward);
  const std::string whose =
      in.outward.helpers_from == NodeOutward::HelpersFrom::Set ? "you named it" : "the organisation's";

  // Each helper, contacted or not.
  for (size_t i = 0; i < in.outward.helpers.size(); ++i) {
    const std::string& multiaddr = in.outward.helpers[i];
    const std::string peer_id = i < helper_ids.size() ? helper_ids[i] : std::string();
    NodeParty row;
    row.kind = "helper";
    row.who = AddressHost(multiaddr);
    row.for_what = "lookups, the reach check, parking";
    row.opened_by = "node";
    const auto seen = std::find_if(in.mesh.begin(), in.mesh.end(),
                                   [&](const mesh::MeshParty& p) { return !peer_id.empty() && p.peer_id == peer_id; });
    std::string note = "public node " + row.who + " (" + whose + "): ";
    if (seen == in.mesh.end()) {
      row.count_today = 0;
      note += "not contacted in the last 24 hours";
    } else {
      row.opened_by = OpenedBy(seen->links_opened_by_us, seen->links_opened_by_them);
      AddSeen(row, *seen);
      row.count_today = seen->count;
      row.last_ms = seen->last_at_ms;
      const std::vector<std::string> purposes = Purposes(*seen);
      note += "contacted " + Times(seen->count) + " in the last 24 hours" +
              (purposes.empty() ? std::string() : ", for " + JoinWords(purposes));
    }
    row.note = note;
    view.parties.push_back(std::move(row));
  }

  if (in.outward.listed && !in.directory.empty()) {
    NodeParty row;
    row.kind = "directory";
    row.who = in.directory;
    row.for_what = "the row, the heartbeat";
    row.opened_by = "node";
    row.note =
        "directory at " + in.directory + ": lists this node; renewed every 12 hours and when its addresses change";
    view.parties.push_back(std::move(row));
  }

  if (!in.mapping.empty()) {
    NodeParty row;
    row.kind = "router";
    row.who = "your router";
    row.for_what = "the port mapping";
    row.opened_by = "node";
    const int port = AddressPort(in.mapping_address);
    row.note = "your router: keeps " + (port > 0 ? "port " + std::to_string(port) : std::string("a port")) + " open (" +
               MappingProtocolWords(in.mapping) + ")" + (in.mapping_verified ? "" : ", not checked from outside yet");
    view.parties.push_back(std::move(row));
  }

  for (const std::string& network : in.payment_networks) {
    NodeParty row;
    row.kind = "payment_network";
    row.who = network;
    row.for_what = "reading payments to this node";
    row.opened_by = "node";
    row.note = "payment network " + network + ": read for payments to this node";
    view.parties.push_back(std::move(row));
  }

  // The mesh's other parties: the ledger role's peers, the apps of the people it serves, and the rest.
  uint32_t ledger_peers = 0;
  uint64_t ledger_count = 0;
  uint32_t ledger_by_us = 0;
  uint32_t ledger_by_them = 0;
  int64_t ledger_last = 0;
  uint32_t apps = 0;
  uint64_t apps_count = 0;
  int64_t apps_last = 0;
  NodeParty ledger_seen;
  NodeParty apps_seen;
  std::vector<const mesh::MeshParty*> others;
  for (const mesh::MeshParty& party : in.mesh) {
    if (std::find(helper_ids.begin(), helper_ids.end(), party.peer_id) != helper_ids.end()) {
      continue;
    }
    if (IsLedgerPeer(party)) {
      ++ledger_peers;
      ledger_count += party.count;
      ledger_by_us += party.links_opened_by_us;
      ledger_by_them += party.links_opened_by_them;
      ledger_last = std::max(ledger_last, party.last_at_ms);
      AddSeen(ledger_seen, party);
    } else if (UsesAService(party)) {
      ++apps;
      apps_count += party.count;
      apps_last = std::max(apps_last, party.last_at_ms);
      AddSeen(apps_seen, party);
    } else {
      others.push_back(&party);
    }
  }
  if (ledger_peers > 0) {
    NodeParty row = std::move(ledger_seen);
    row.kind = "ledger";
    row.who = "ledger network";
    row.for_what = "the ledger role";
    row.opened_by = OpenedBy(ledger_by_us, ledger_by_them);
    row.count_today = ledger_count;
    row.last_ms = ledger_last;
    row.note = "ledger network: " + std::to_string(ledger_peers) + (ledger_peers == 1 ? " peer" : " peers");
    view.parties.push_back(std::move(row));
  }
  if (apps > 0 || in.accounts.value_or(0) > 0) {
    NodeParty row = std::move(apps_seen);
    row.kind = "accounts";
    row.who = in.accounts ? std::to_string(*in.accounts) + (*in.accounts == 1 ? " account's apps" : " accounts' apps")
                          : std::to_string(apps) + (apps == 1 ? " app" : " apps");
    row.for_what = "this node's services";
    row.opened_by = "them";
    row.count_today = apps_count;
    row.last_ms = apps_last;
    row.note = row.who + ": " + std::to_string(apps) + (apps == 1 ? " device" : " devices") + " in the last 24 hours";
    view.parties.push_back(std::move(row));
  }
  size_t shown = 0;
  for (const mesh::MeshParty* party : others) { // most frequent first, as the mesh gave them
    // A caller is a peer that opened links here more than once in the period (HN010); one contact is only counted.
    if (shown >= kOthersShown || (party->links_opened_by_us == 0 && party->links_opened_by_them <= 1)) {
      ++view.more;
      continue;
    }
    ++shown;
    NodeParty row;
    const bool them = party->links_opened_by_them > 0;
    row.kind = them ? "caller" : "peer";
    row.who = party->address.empty() ? party->peer_id : AddressHost(party->address);
    const std::vector<std::string> purposes = Purposes(*party);
    row.for_what = purposes.empty() ? std::string("nothing this node offers") : JoinWords(purposes);
    row.opened_by = OpenedBy(party->links_opened_by_us, party->links_opened_by_them);
    AddSeen(row, *party);
    row.count_today = party->count;
    row.last_ms = party->last_at_ms;
    row.note = them ? "node " + row.who + ": contacted this node " + Times(party->count) +
                          " in the last 24 hours, for " + row.for_what
                    : "node " + row.who + ": contacted by this node " + Times(party->count) +
                          " in the last 24 hours, for " + row.for_what;
    view.parties.push_back(std::move(row));
  }

  view.kind_line = KindLine(in.outward, view.parties);
  return view;
}

void AddNodeParties(Object& into, const NodeOutward& outward, const NodePartiesView& view) {
  Object helpers;
  helpers.set("source", HelpersFromKey(outward.helpers_from));
  std::vector<Value> nodes(outward.helpers.begin(), outward.helpers.end());
  helpers.set("nodes", ArrayValue(std::move(nodes)));
  into.set("helpers", helpers);
  Object listed;
  listed.set("value", outward.listed);
  listed.set("source", outward.listed_set ? "set" : "default");
  into.set("listed", listed);
  into.set("kind", view.kind_line);
  std::vector<Value> rows;
  for (const NodeParty& party : view.parties) {
    Object row;
    row.set("kind", party.kind);
    row.set("who", party.who);
    row.set("for", party.for_what);
    row.set("opened_by", party.opened_by);
    if (party.count_today) {
      row.setJsonUInt("count_today", *party.count_today);
    }
    if (party.last_ms > 0) {
      row.set("last_ms", party.last_ms);
    }
    if (party.links_by_node > 0 || party.links_by_them > 0) {
      Object links;
      links.set("by_node", static_cast<int64_t>(party.links_by_node));
      links.set("by_them", static_cast<int64_t>(party.links_by_them));
      row.set("links", links);
    }
    for (const auto& [key, counts] :
         {std::pair<const char*, const std::map<std::string, uint32_t>*>{"asked", &party.asked},
          {"opened", &party.opened}}) {
      if (!counts->empty()) {
        Object by_purpose;
        for (const auto& [purpose, count] : *counts) {
          by_purpose.set(purpose, static_cast<int64_t>(count));
        }
        row.set(key, by_purpose);
      }
    }
    row.set("note", party.note);
    rows.push_back(ObjectValue(row));
  }
  into.set("parties", ArrayValue(std::move(rows)));
  if (view.more > 0) {
    into.setJsonUInt("parties_more", view.more);
  }
}

std::string NodePartiesText(const Object& status) {
  std::string out;
  if (const auto kind = status.getString("kind")) {
    out += *kind + "\n";
  }
  const Array* rows = status.getArray("parties");
  if (rows == nullptr) {
    return out;
  }
  out += "\nWho this node talks to (the last 24 hours):\n";
  for (const Value& value : rows->elements) {
    if (const Object* row = asObject(value)) {
      out += "  " + row->getString("note").value_or(row->getString("who").value_or("")) + "\n";
      out += PartyDetail(*row);
    }
  }
  if (const auto more = status.getNonNegInt("parties_more"); more && *more > 0) {
    out += "  and " + std::to_string(*more) + " others\n";
  }
  return out;
}

} // namespace pp::node
