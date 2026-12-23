#pragma once

#include "common/Error.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/**
 * Why a ledger's answer is missing: the code of the Error a PaymentLedger returns (projects/relay-payment RP012).
 * Any other code: the ledger didn't answer, for a reason in the message.
 */
enum class LedgerFault : int32_t {
  /** No node gave an answer that checks. */
  kUnreachable = 1,
  /** The nodes serve another network, or another block 0, than the card's. */
  kWrongNetwork = 2,
  /** This node holds evidence the history is in doubt (two signed tips at one height, a final block replaced). */
  kInDoubt = 3,
  /** No node shows a signed tip newer than the network's heartbeat plus 10 minutes. */
  kStale = 4,
  /** A long run of blocks is being read, a part each read: nothing is wrong, ask again. */
  kCatchingUp = 5,
};

/** The fault an Error carries; none for any other error. */
inline std::optional<LedgerFault> LedgerFaultOf(const Error& error) {
  if (error.code >= static_cast<int32_t>(LedgerFault::kUnreachable) &&
      error.code <= static_cast<int32_t>(LedgerFault::kCatchingUp)) {
    return static_cast<LedgerFault>(error.code);
  }
  return std::nullopt;
}

/** The ledger as the watcher needs it: what this node checked, never a ledger node's word (RP012). */
struct LedgerStatus {
  std::string network_id;
  /** The highest block the newest verified tip shows final; none while none is. */
  std::optional<uint64_t> finalized_height;
  /** How long ago the newest verified tip's slot started; none before one verified. */
  std::optional<int64_t> tip_age_s;
  /** Reads that skipped a ledger node 30 slots or more behind, since start. */
  uint64_t behind_total = 0;
  /** The beacon's signed statements of the final block that named another block than the headers give, since start. */
  uint64_t final_refused_total = 0;
};

/** One transfer to an account, in a block checked under a verified tip (pp-ledger's `TX_TO_ACCOUNT` filter). */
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
 * from its network card or the settings, and nodes to read from. Every answer is one this node checked, as a wallet
 * does (RP012): no ledger node's word is taken. Errors carry a LedgerFault. Implementations are thread-safe: the
 * watcher's thread and the quote call both read.
 */
class PaymentLedger {
public:
  virtual ~PaymentLedger() = default;

  /** The network's id and genesis hash (raw), from its card or the settings: never from what a node says. */
  virtual const std::string& NetworkId() const = 0;
  virtual const std::string& GenesisHash() const = 0;

  /** Brings the ledger up to the newest tip that verifies, and its status then. */
  virtual Roe<LedgerStatus> Status() = 0;
  /**
   * Status for a call a person waits on (a quote, an offer): it reads only briefly and never waits long behind a
   * watcher's read; a long run under way answers kCatchingUp. By default, Status().
   */
  virtual Roe<LedgerStatus> Glance() { return Status(); }
  /** The status at the last read, the tip's age as of now; none before a tip verified. */
  virtual std::optional<LedgerStatus> Held() const { return std::nullopt; }
  /** Transfers to `account` in final blocks from `from` on; `after` (raw, empty on a first read) is block from-1's. */
  virtual Roe<LedgerTransfersPage> TransfersTo(uint64_t account, uint64_t from, const std::string& after) = 0;
  /**
   * Where a read of transfers to `account` from `from` starts (`next_height` and `last_hash`, no transfers), for a
   * new cursor at the final height + 1: a ledger that holds the final block's hash answers without reading. By
   * default, TransfersTo(account, from, "").
   */
  virtual Roe<LedgerTransfersPage> CursorAt(uint64_t account, uint64_t from) { return TransfersTo(account, from, ""); }
  /** Whether the account exists, by a proof against a checked block; an error when no node gives one that checks. */
  virtual Roe<bool> AccountExists(uint64_t account) = 0;
  /**
   * Transfers to `account` from `from` up to the ledger's tip, final or not, each with its block's `final_at_s`
   * (pp-specs PAYMENT.md § Admitted before it is final). An error from a ledger that can't read ahead of finality (a
   * heartbeat longer than admission's hour): then nobody is admitted early.
   */
  virtual Roe<LedgerTransfersPage> TailTo(uint64_t account, uint64_t from, const std::string& after) {
    (void)account;
    (void)from;
    (void)after;
    return Error("this ledger is read up to its final height only");
  }
};

} // namespace pp::node::relay
