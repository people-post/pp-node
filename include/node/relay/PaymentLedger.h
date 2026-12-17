#pragma once

#include "common/Error.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/** The ledger's status as the watcher needs it (pp-ledger SERVICE_API § Following the chain). */
struct LedgerStatus {
  std::string network_id;
  /** The highest final block; none while no block is final. */
  std::optional<uint64_t> finalized_height;
  /** Set when the node reports its history in doubt (two histories, a takeover under way): why, for a person. */
  std::optional<std::string> doubt;
};

/** One transfer to an account in a final block (pp-ledger's transfers read, `TX_TO_ACCOUNT`). */
struct LedgerTransfer {
  /** Its block and its record's index there: together they name it on one network. */
  uint64_t height = 0;
  uint64_t index = 0;
  /** True for a `T_DEFAULT` transfer; false for the record that opened the account. */
  bool is_transfer = false;
  uint64_t token_id = 0;
  uint64_t amount = 0;
  /** As its sender signed it: raw bytes. */
  std::string meta;
  /** Unix seconds from which its block is final: set in a read through the tip (TailTo), 0 otherwise. */
  int64_t final_at_s = 0;
};

/** One page of transfers to an account, read from a height on. */
struct LedgerTransfersPage {
  std::string network_id;
  /** Block 0's hash, raw; empty when the node does not hold it. */
  std::string genesis_hash;
  std::optional<uint64_t> finalized_height;
  /** The node's block `from - 1` is not the one named: nothing was read. */
  bool rewound = false;
  /** In block order, then record order. */
  std::vector<LedgerTransfer> transfers;
  /** The next block to read and the hash (raw) of the one before it: the next read's `from` and `after`. */
  uint64_t next_height = 0;
  std::string last_hash;
};

/**
 * The ledger network a relay is paid on, as the watcher reads it (projects/relay-payment RP003): its id and genesis
 * from its network card or the settings, and nodes to read from. Implementations are thread-safe: the watcher's
 * thread and the quote call both read.
 */
class PaymentLedger {
public:
  virtual ~PaymentLedger() = default;

  /** The network's id and genesis hash (raw), from its card or the settings: never from what a node says. */
  virtual const std::string& NetworkId() const = 0;
  virtual const std::string& GenesisHash() const = 0;

  /** The ledger's status. */
  virtual Roe<LedgerStatus> Status() = 0;
  /** Transfers to `account` in final blocks from `from` on; `after` (raw, empty on a first read) is block from-1's. */
  virtual Roe<LedgerTransfersPage> TransfersTo(uint64_t account, uint64_t from, const std::string& after) = 0;
  /** Whether the account exists; an error when the node can't say. */
  virtual Roe<bool> AccountExists(uint64_t account) = 0;
  /**
   * Transfers to `account` from `from` up to the ledger's tip, final or not, each with its block's `final_at_s`
   * (pp-specs PAYMENT.md § Admitted before it is final; pp-ledger TX_TO_ACCOUNT version 2). An error from a ledger that
   * can't read ahead of finality (a node before pp-ledger lib-v4.5.0): then nobody is admitted early.
   */
  virtual Roe<LedgerTransfersPage> TailTo(uint64_t account, uint64_t from, const std::string& after) {
    (void)account;
    (void)from;
    (void)after;
    return Error("this ledger is read up to its final height only");
  }
};

} // namespace pp::node::relay
