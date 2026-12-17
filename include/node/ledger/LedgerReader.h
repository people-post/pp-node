#pragma once

#include "mesh/host/MeshHost.h"
#include "common/Error.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

/**
 * Reading a ledger network from the node (projects/relay-payment RP003): its network cards, and final transfers to an
 * account through pp-ledger's client on the node's own Amp. Plain types: pp-ledger's stay in this capability.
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

struct ChainStatus {
  std::string network_id;
  std::optional<uint64_t> finalized_height;
  /** Why the node's history is in doubt (an equivocation, a recovery pending); none when it isn't. */
  std::optional<std::string> doubt;
};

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

/**
 * Reads one ledger network through its nodes, in turn: a node that fails a read gives way to the next for the
 * following read. Runs pp-ledger's client on the mesh's Amp (its guest view, as the ledger role does). Thread-safe;
 * calls block, so never on the mesh's io lane. Close (or destroy) it before the mesh stops.
 */
class ChainReader {
public:
  /** Fails when the mesh isn't started or no node is given. */
  static Roe<std::unique_ptr<ChainReader>> Open(mesh::MeshHost& mesh, std::vector<std::string> nodes);
  ~ChainReader();
  ChainReader(const ChainReader&) = delete;
  ChainReader& operator=(const ChainReader&) = delete;

  Roe<ChainStatus> Status();
  /**
   * Final transfers to `account` from `from` on; `after` (raw) is block from-1's hash, empty on a first read.
   * `through_tip`: up to the tip, each with its block's `final_at` (pp-ledger TX_TO_ACCOUNT version 2, lib-v4.5.0;
   * a node before it refuses the read).
   */
  Roe<ChainTransfersPage> TransfersTo(uint64_t account, uint64_t from, const std::string& after,
                                      bool through_tip = false);
  /** Whether the account exists; an error when the node can't say (a node before pp-ledger lib-v4.4.0 can't). */
  Roe<bool> AccountExists(uint64_t account);

  /** Stops using the mesh: reads fail from here on. Idempotent. */
  void Close();

private:
  struct Impl;
  explicit ChainReader(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

} // namespace pp::node::ledger
