#pragma once

#include "node/ledger/LedgerReader.h"

#include "mesh/host/MeshHost.h"
#include "common/Error.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

/**
 * A ledger network read as a wallet reads it (projects/relay-payment RP012): no node is taken at its word. Block 0 is
 * checked against the card's genesis hash; the beacon's authority is replayed from it; each signed tip is verified
 * under that authority; every block is checked under a verified tip (its hash, its link to the one below, its records
 * against `txRoot`); the final block is the highest one the tip shows final (pp-ledger FN009); an account's existence
 * is read from a proof against a checked block's state root. Plain types: pp-ledger's stay in this capability.
 */
namespace pp::node::ledger {
using namespace ::pp::core;

class LedgerSource;

/** Why a checked read gave nothing: the code of its Error. */
enum class CheckFault : int32_t {
  /** No node gave an answer that checks; the message says what each did. */
  kUnreachable = 1,
  /** Every node that answered serves another network, or another block 0, than the card's. */
  kWrongNetwork = 2,
  /**
   * The relay holds the evidence itself: two signed tips at one height naming different blocks, or a chain under a
   * verified tip that replaces a block it read as final. It stays so until the process restarts: a person must look.
   */
  kInDoubt = 3,
  /** The newest verified tip is older than the network's heartbeat plus 10 minutes. */
  kStale = 4,
  /** A long run of blocks is being read, a bounded part each call: ask again (nothing is wrong). */
  kCatchingUp = 5,
};

/** The fault of an Error from this class; none for another error. */
std::optional<CheckFault> FaultOf(const Error& error);

/** Where the checked chain stands. */
struct CheckedStatus {
  /** The newest verified tip, and how long ago its slot started. */
  uint64_t tip_height = 0;
  int64_t tip_age_s = 0;
  /** The highest block that tip shows final; none while none is. */
  std::optional<uint64_t> final_height;
  /** The network's heartbeat (`heartbeatSlots` × slot), in seconds; 0 when it has none. */
  uint64_t heartbeat_s = 0;
  /** Reads that skipped a node 30 slots or more behind the highest tip verified, since start. */
  uint64_t behind_total = 0;
  /** Whether the beacon's statement of the final block (FN010) came with that tip and matched the held headers. */
  bool final_stated = false;
  /**
   * Statements of the final block that verified (the beacon's key signed them) but named another block than the
   * held headers give: refused, FN009's block taken, since start.
   */
  uint64_t final_refused_total = 0;
};

/**
 * One ledger network, checked. It holds, in memory, the authority, the newest verified tip, and a compact entry per
 * block from the last final block read up to the tip (hash, `finalAt`, and the transfers to each account asked for).
 * The nodes are the card's, read in turn: a node whose answer doesn't check gives way to the next. Thread-safe; calls
 * block, so never on the mesh's io lane. Close (or destroy) it before the mesh stops.
 */
class CheckedLedger {
public:
  struct Options {
    /** The card's network id and block 0's hash (raw, 32 bytes): never what a node says. */
    std::string network_id;
    std::string genesis_hash;
    /** Unix seconds; empty: the system clock. */
    std::function<int64_t()> clock_s;
    /** Blocks fetched in one call at most, and the time it may take; a longer run goes on next call (kCatchingUp). */
    size_t blocks_per_call = 2000;
    std::chrono::milliseconds time_per_call{15000};
    /** What a Glance may wait for the reader and then read, and what AccountExists may read. */
    std::chrono::milliseconds glance_time{1000};
    /**
     * A transfer's meta longer than this is held empty: what a reader counts by is short (a payment reference is 31
     * bytes), and a payer must not fill the relay's memory with long ones.
     */
    size_t max_meta = 64;
    /**
     * What this relay kept from before it started, as `keep` gave it; empty: nothing. The highest beacon certificate
     * it held and the lowest tip of that certificate's generation it verified (pp-ledger B038), versioned: a format
     * of this reader's own, not read by anything else. Not trusted as it stands: the first authority a node shows
     * after the start checks the certificate as one that node held out of band, and the tip as one of its
     * generation. One that doesn't read or check is dropped and said, never a stop.
     */
    std::string kept;
    /**
     * Called with the bytes to keep for the next start when the highest certificate held changes (once per beacon
     * generation, or a replacement at one, at most) or a lower tip of its generation is taken. Called while a read
     * holds the reader: keep it short.
     */
    std::function<void(const std::string&)> keep;
  };

  /** A node this many slots behind the highest verified tip is skipped for that read. */
  static constexpr uint64_t kBehindSlots = 30;
  /** A kept file larger than this is not read: a certificate and a tip take a few tens of KiB. */
  static constexpr size_t kKeptMaxBytes = 256 * 1024;
  /** A tip older than the heartbeat by this much is stale. */
  static constexpr int64_t kStaleMarginS = 600;
  /** Admission before finality holds until an hour past `finalAt` (RP008): a longer heartbeat admits nobody early. */
  static constexpr int64_t kAdmissionMarginS = 3600;
  /** Blocks in one page of transfers. */
  static constexpr uint64_t kPageBlocks = 1000;
  /**
   * Seconds a block asked for (a read's `from` - 1) stays held under the final block after the last time any read
   * asked for it: several of a watcher's passes, so a cursor further down keeps what is read for it.
   */
  static constexpr int64_t kAskedKeepS = 300;
  /** Calls in a row a catch-up may make no progress before it counts as the nodes not answering. */
  static constexpr int kStallsBeforeFailure = 5;

  /** The card's nodes over the mesh's Amp (its guest view). Fails when the mesh isn't started or no node is named. */
  static Roe<std::unique_ptr<CheckedLedger>> Open(mesh::MeshHost& mesh, const NetworkCardInfo& card);
  /** On the card's nodes, with `options`; their network and genesis are the card's. */
  static Roe<std::unique_ptr<CheckedLedger>> Open(mesh::MeshHost& mesh, const NetworkCardInfo& card, Options options);
  /** Over the given nodes, read in turn (tests). */
  static std::unique_ptr<CheckedLedger> OpenOn(std::vector<std::unique_ptr<LedgerSource>> nodes, Options options);
  /**
   * `options` keeping the highest certificate and the lowest tip of its generation in the file at `path`: `kept` read
   * from it (nothing when it is absent; one that can't be read, or is larger than kKeptMaxBytes, is said and not
   * used) and `keep` writing it there whole (AtomicFileWrite, synced). A failed write is said; the reader goes on.
   */
  static Options KeepingAt(const std::string& path, Options options);

  /** What a beacon certificate record says of itself, read unchecked (its signatures are the next read's to check). */
  struct CertificateClaim {
    std::string network_id;
    uint64_t generation = 0;
    /** The block it vouches for, a takeover's; none: a rotation's. */
    std::optional<uint64_t> cutover_height;
  };
  /** `record`, a packed `T_BEACON_CERT` record of generation 2 or above, read unchecked; else why not. */
  static Roe<CertificateClaim> ClaimOf(const std::string& record);
  /** What `kept` (KeepingAt's file) holds, read unchecked: its certificate's claim, and whether a tip goes with it. */
  struct KeptClaim {
    CertificateClaim certificate;
    bool generation_tip = false;
  };
  /** None when `kept` doesn't read as a kept file. */
  static std::optional<KeptClaim> ClaimOfKept(const std::string& kept);
  /**
   * `kept` (KeepingAt's file, or empty) with `record` (ClaimOf's) put in as the certificate to keep, as a read that
   * held it would: an operator hands one to a relay that never met it. Input like any kept certificate: the next read
   * checks it, and it bounds nothing until one does. The file never goes down: refused when it doesn't supersede the
   * one kept (a higher generation, or at one generation a takeover's over a rotation's); the same certificate leaves
   * `kept` as it is, its tip with it; another drops the kept tip with the certificate it went with. A `kept` that
   * doesn't read is replaced, as a read would drop it.
   */
  static Roe<std::string> KeptWith(const std::string& kept, const std::string& record);
  ~CheckedLedger();
  CheckedLedger(const CheckedLedger&) = delete;
  CheckedLedger& operator=(const CheckedLedger&) = delete;

  /**
   * Brings the chain up to the newest tip a node shows that verifies: the current node's and, when the card names
   * more than one, the next one's. Then where it stands; else why not (FaultOf). A stale tip still moves the chain.
   * Every tip is bounded by the highest beacon certificate any read showed, held even when no tip was taken (and
   * across starts with KeepingAt); a certificate with no cutover, held before a block commits it, by the lowest tip
   * of its generation any read showed (pp-ledger B038). A read that brings nothing newer moves on by one node.
   */
  Roe<CheckedStatus> Follow();
  /**
   * Follow for a call a person waits on: it waits at most glance_time for a read under way (else kCatchingUp) and
   * reads for at most glance_time, so a short run since the last read is read here and a long one goes on in Follow.
   * The time bounds the wait and the walk, not a request: against nodes that don't answer, it takes as long as its
   * requests' timeouts.
   */
  Roe<CheckedStatus> Glance();
  /** Where it stood at the last Follow, the tip's age as of now; none before a tip verified. Never waits on a read. */
  std::optional<CheckedStatus> LastStatus() const;

  /**
   * Transfers to `account` in checked blocks from `from` on (a page of up to kPageBlocks blocks): up to the final
   * block, or with `through_tip` up to the tip, each then with its block's `final_at`. `after` (raw) is block
   * from-1's hash, empty on a first read; a different one gives `rewound` and nothing else. A block below what is
   * held is fetched and checked by its link down from the held ones. An account asked for the first time is
   * scanned in the held blocks: kCatchingUp while that is under way. Each block a read asks from stays held while
   * any read asked for it within kAskedKeepS: one caller's read never shortens another's.
   */
  Roe<ChainTransfersPage> TransfersTo(uint64_t account, uint64_t from, const std::string& after, bool through_tip);
  /**
   * Where a read from `from` (at most the final height + 1) starts, from what is held, without fetching: a page with
   * no transfers, `next_height` = `from` and `last_hash` block from-1's. For a call a person waits on: it waits at
   * most glance_time for a read under way (else kCatchingUp). A block under the held ones is kCatchingUp too.
   */
  Roe<ChainTransfersPage> CursorAt(uint64_t from);

  /**
   * Whether `account` exists, by a node's proof against the state root of a block checked under a verified tip
   * (pp-ledger verify::checkAccountProof). A node's proof is of its newest block: one that doesn't check, is of a
   * block not checked here, or is kBehindSlots or more under the verified tip counts as not answering, and the next
   * node is asked. An error when none gives one that checks. For a call a person waits on: it waits at most
   * glance_time for a read under way and reads for at most that long; kCatchingUp while a long run is read.
   */
  Roe<bool> AccountExists(uint64_t account);

  /** Stops reading: a read under way stops at its next block, and calls fail from here on. Idempotent. */
  void Close();

private:
  struct Impl;
  explicit CheckedLedger(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

} // namespace pp::node::ledger
