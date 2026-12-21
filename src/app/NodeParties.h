#pragma once

#include "app/NodeOutward.h"
#include "mesh/host/MeshParties.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node {

/**
 * One party of the node (projects/home-node HN010): someone it talked to in the last 24 hours, or one it is set to
 * talk to. The page shows `note`; `/status` the row.
 */
struct NodeParty {
  /** `helper`, `directory`, `router`, `payment_network`, `ledger`, `accounts`, `caller` (opened links to the node) or
   * `peer` (the node opened links to it, on need). */
  std::string kind;
  /** An address, a PeerId, a host or a network's name; for `accounts`, a count in words. */
  std::string who;
  /** What for, in words. */
  std::string for_what;
  /** `node`, `them` or `both`. */
  std::string opened_by;
  /** Links and channels in the last 24 hours; none where the node doesn't count them. */
  std::optional<uint64_t> count_today;
  /** Unix ms of the last of them; 0: none, or not counted. */
  int64_t last_ms = 0;
  /** From the mesh's log, for the parties it saw (zero and empty for the node's own rows): links this node opened and
   * links they opened; what this node asked of them and what they opened here, each by purpose (MeshPartyPurpose:
   * `lookup`, `directory`, `reach_probe`, `punch`, `relay`, `media_relay`, or a product's protocol id) → channels. */
  uint32_t links_by_node = 0;
  uint32_t links_by_them = 0;
  std::map<std::string, uint32_t> asked;
  std::map<std::string, uint32_t> opened;
  /** The page's line. */
  std::string note;
};

/** What the node knows of who it talks to: its two settings, the mesh's log, and its own parties. */
struct NodePartiesInput {
  NodeOutward outward;
  /** MeshHost::Parties: the peers of the last 24 hours, most frequent first. */
  std::vector<mesh::MeshParty> mesh;
  /** The directory's host (its base URL's), read only where the node is listed; empty: none. */
  std::string directory;
  /** The router mapping: its protocol (`upnp`, `nat_pmp`, `pcp`; empty: none), its address and whether an outsider
   * verified it. */
  std::string mapping;
  std::string mapping_address;
  bool mapping_verified = true;
  /** The payment networks the node reads (its relay's networks). */
  std::vector<std::string> payment_networks;
  /** Accounts registered at its relay; none without one. */
  std::optional<int64_t> accounts;
};

/** The kind line and the list. */
struct NodePartiesView {
  /** What the two settings decide, built from the parties the node opens (HN010). */
  std::string kind_line;
  std::vector<NodeParty> parties;
  /** Callers and peers beyond the ten shown. */
  size_t more = 0;
};

/** The view: helpers first (each, contacted or not), then the directory, the router, payment, ledger, accounts,
 * then the ten most frequent other callers and peers. */
NodePartiesView NodePartiesFor(const NodePartiesInput& in);

/** The host of a URL (`https://host:443/path` → `host:443`); empty for an empty URL. */
std::string UrlHost(const std::string& url);

/** The port in an address (`/ip4/…/udp/4001/…`, `ip:4001`, `[v6]:4001`); 0: none. */
int AddressPort(const std::string& address);

/** `UPnP`, `NAT-PMP`, `PCP` for a mapping protocol's key; the key itself otherwise. */
std::string MappingProtocolWords(const std::string& key);

/** `/status`'s `helpers` ({source, nodes}), `listed` ({value, source}) and `parties` (rows, and `more`); a row the
 * mesh saw adds `links` ({by_node, by_them}), `asked` and `opened` (purpose → channels). */
void AddNodeParties(Object& into, const NodeOutward& outward, const NodePartiesView& view);

/** The rows as the shell prints them (`pp-node operator status`), from `/status`'s JSON; empty when it has none. */
std::string NodePartiesText(const Object& status);

} // namespace pp::node
