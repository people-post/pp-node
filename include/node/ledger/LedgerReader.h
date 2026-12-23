#pragma once

#include "common/Error.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

/**
 * Reading a ledger network from the node (projects/relay-payment RP003): its network cards, and the types a checked
 * read gives (CheckedLedger, RP012). Plain types: pp-ledger's stay in this capability.
 */
namespace pp::node::ledger {
using namespace ::pp::core;

/** A network as its card names it (pp-ledger's `pp-ledger-network-card` v1). */
struct NetworkCardInfo {
  std::string network_id;
  /** Block 0's hash, raw (32 bytes). */
  std::string genesis_hash;
  /** Nodes to ask: multiaddrs ending in /p2p/<PeerId>. */
  std::vector<std::string> nodes;
};

/**
 * The cards in `folder` (each `*.json` file one card), by network id. A file that isn't a card is skipped, and two
 * cards for one network with different genesis hashes are both dropped: each is said in `problems`. No folder: none.
 */
std::map<std::string, NetworkCardInfo> ReadNetworkCards(const std::string& folder, std::vector<std::string>* problems);

/** A genesis hash in hex (64 digits) as raw bytes; none when it isn't one. */
std::optional<std::string> GenesisFromHex(const std::string& hex);

struct ChainTransfer {
  uint64_t height = 0;
  uint64_t index = 0;
  /** A `T_DEFAULT` transfer; false for the record that opened the account. */
  bool is_transfer = false;
  uint64_t token_id = 0;
  uint64_t amount = 0;
  std::string meta;
  /** Unix seconds from which its block is final (a read through the tip; 0 in a final-only read). */
  int64_t final_at = 0;
};

struct ChainTransfersPage {
  std::string network_id;
  std::string genesis_hash;
  std::optional<uint64_t> finalized_height;
  bool rewound = false;
  std::vector<ChainTransfer> transfers;
  uint64_t next_height = 0;
  std::string last_hash;
};

} // namespace pp::node::ledger
