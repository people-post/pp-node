#pragma once

#include "node/relay/PaymentLedger.h"
#include "node/relay/PaymentStore.h"
#include "node/relay/Periodic.h"
#include "core/net/certificate/NodeRelayRecords.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <variant>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/**
 * Watches the ledger for the transfers that pay the relay's quotes (pp-specs PAYMENT.md § What the relay counts;
 * projects/relay-payment). One thread: it reads once at start, then every interval, and only while a reference is
 * open; idle, it reads nothing. Each (network, `pay_to`) is read from its cursor over final blocks, and what counts is
 * counted in the store (PaymentStore::Count).
 *
 * What it reads is what this node checked, as a wallet does (projects/relay-payment RP012): blocks under a verified
 * tip, never a ledger node's word.
 *
 * The relay can't take payment on a network (no quote, nothing credited) while: it has no network card or setting for
 * it; no ledger node gives an answer that checks (3 failed reads in a row); the nodes serve another network or genesis
 * than the card's; no node shows a tip newer than the heartbeat plus 10 minutes; or the history is in doubt (a rewind
 * below a read cursor, or evidence this node holds). Each has a reason, logged when it starts. Reading again re-checks
 * it, except a doubt this node holds: that waits for a person. A long run of blocks (a first start, a stop of days) is
 * read a part each pass, and counts once it is all read.
 *
 * After the final read, each pass reads the tail too: the blocks past the final cursor up to the tip (PAYMENT.md
 * § Admitted before it is final), into PaymentStore::PutSeen. The tail is read afresh from the final cursor every
 * pass, so a block the ledger dropped is simply no longer seen. A ledger that can't read ahead (a heartbeat longer than
 * admission's hour) admits nobody early; it is logged once and takes nothing else away.
 */
class PaymentWatcher {
public:
  /** The ledger of a network, from its card or the settings; null when the relay has neither. */
  using Resolve = std::function<std::shared_ptr<PaymentLedger>(const std::string& network_id)>;

  struct Options {
    Resolve ledger;
    /** Epoch milliseconds; empty: the system clock. */
    std::function<int64_t()> clock;
    std::chrono::milliseconds interval{20000};
    /** Pages read for one account in one pass (a page is at most 1,000 blocks); the rest the next pass. */
    int max_pages = 50;
  };

  /** Failed reads in a row before a network is unavailable. */
  static constexpr int kFailuresBeforeUnavailable = 3;
  /** How long a call refused while a ledger catches up keeps its network read with nothing open (5 minutes). */
  static constexpr int64_t kWantedMs = 5 * 60 * 1000;

  struct Availability {
    bool available = true;
    /** Why not, for the status page and the log. */
    std::string reason;
    /** Why not, as the contract names it: `payment_unavailable`'s `body.reason` (PAYMENT.md § Refusals). */
    core::RelayPaymentUnavailableReason code = core::RelayPaymentUnavailableReason::kNone;
  };
  /** Where a new reference is read from, or why the relay can't take payment on its network now. */
  using CursorStart = std::variant<PaymentCursor, Availability>;

  PaymentWatcher(std::shared_ptr<PaymentStore> store, Options options);
  ~PaymentWatcher();
  PaymentWatcher(const PaymentWatcher&) = delete;
  PaymentWatcher& operator=(const PaymentWatcher&) = delete;

  /** Starts the thread: a read now, then every interval. */
  void Start();
  /** Stops it, waiting for a read under way. Idempotent. */
  void Stop();

  /** One pass: drops ended references, then reads each open (network, `pay_to`). The thread's task. */
  void ReadOnce();

  /**
   * Where a new reference to `target` is read from (RP006): the ledger's final height + 1, read now. Else why not, when
   * the relay can't take payment on the target's network, or its account doesn't exist there: a quote isn't made then.
   */
  CursorStart StartCursor(const PaymentTarget& target);

  /**
   * Reads, now, whether `target`'s account exists on its ledger (relay-payment RP011, for `offer-set`): available when
   * it does; else `no_account`, or why the ledger couldn't say (`ledger_unreachable`, `no_network`, `wrong_network`,
   * `history_in_doubt`).
   */
  Availability CheckPayTo(const PaymentTarget& target);

  /** Whether the relay can take payment on `network` now. */
  Availability Available(const std::string& network) const;
  /** Where `network`'s ledger stood at its last read (for the metrics); none before a tip verified. */
  std::optional<LedgerStatus> Held(const std::string& network) const;

private:
  struct NetworkState {
    int failures = 0;
    std::string last_failure;
    /** Set when reading found a reason to stop crediting. */
    std::optional<Availability> stopped;
    /** Why its tail can't be read (nobody admitted early); none while it can. */
    std::optional<std::string> no_tail;
  };

  int64_t Now() const;
  void ReadNetwork(const std::string& network, const std::vector<uint64_t>& pay_tos, int64_t now);
  /** Reads one account's pages; a reason to stop, or a failed read. */
  Roe<std::optional<Availability>> ReadTarget(PaymentLedger& ledger, const PaymentTarget& target,
                                              const LedgerStatus& status, int64_t now);
  CursorStart StartFrom(PaymentLedger& ledger, uint64_t pay_to, const LedgerStatus& status);
  /** The target's ledger and its status once its account is read to exist there; else why not. */
  struct Checked {
    std::shared_ptr<PaymentLedger> ledger;
    LedgerStatus status;
    Availability why;
  };
  Checked CheckAccount(const PaymentTarget& target);
  /** Reads `target`'s tail from its final cursor into the store's seen; clears it when the tail can't be read. */
  void ReadTail(PaymentLedger& ledger, const PaymentTarget& target);
  void TailUnread(const std::string& network, const std::string& why);
  void TailRead(const std::string& network);
  void Failed(const std::string& network, const std::string& why);
  void Stopped(const std::string& network, Availability why);
  void Succeeded(const std::string& network);
  /** A call was refused while `network`'s ledger catches up: the passes read it on, though nothing is open there. */
  void Want(const std::string& network);

  std::shared_ptr<PaymentStore> store_;
  Options options_;
  std::mutex read_mu_; // one pass at a time
  mutable std::mutex mu_;
  std::map<std::string, NetworkState> networks_;
  /** Networks a refused call wants read, and until when (ms): a pass follows each, status only, while it catches up. */
  std::map<std::string, int64_t> wanted_;
  Periodic periodic_;
};

} // namespace pp::node::relay
