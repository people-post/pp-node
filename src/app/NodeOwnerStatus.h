#pragma once

#include "app/NodeParties.h"
#include "app/NodeReach.h"
#include "common/ValueJson.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node {

/**
 * The owner's status (projects/home-node HN006, DESIGN § 6): whether the node is up and in use, from what it already
 * keeps. Reachability is apart (NodeReach's ReachWords, HN008). The page shows it in words, `/status` as keys; nothing
 * in it is a secret. Values the node can't read now (a service off, the mesh down) are left out, never shown as zero.
 */
struct NodeOwnerStatus {
  /** When this process started, Unix ms. */
  int64_t started_at_ms = 0;
  /** This build's version. */
  std::string version;
  /** Why an update is due, as a sentence (NodeUpgradeNotice::Due); empty: none known. */
  std::string update_due;

  /** In use: the relay role and the services it serves. Each left out while it can't be read. */
  struct InUse {
    /** Accounts registered at this relay, the owner included. */
    std::optional<int64_t> accounts;
    /** Messages the mailbox holds for them now. */
    std::optional<int64_t> messages_held;
    /** Calls this node relays now (media relay sessions with participants). */
    std::optional<int64_t> calls_now;
    /** Calls this node began relaying since 00:00 UTC (the mesh's sessions started, NodeDayCount). */
    std::optional<uint64_t> calls_today;
    /** Call media relayed for others since 00:00 UTC (NodeDayCount), bytes. */
    std::optional<uint64_t> relayed_bytes_today;
  } in_use;

  /** Payment, on a relay with an owner (projects/relay-payment § 4). */
  struct Payment {
    /** The offer in force to friends: a month's price in minor units; 0 or none: free. */
    int64_t price_minor = 0;
    std::string currency;
    /** A ledger network the relay knows (its cards and settings), and whether it can count payments on it. */
    struct Network {
      std::string id;
      bool available = true;
      /** Why not, the watcher's words; empty while available. */
      std::string reason;
    };
    std::vector<Network> networks;
    /** The offer names this network (empty: free, or none). */
    std::string offer_network;
  };
  std::optional<Payment> payment;

  /** The store, on a relay (projects/store DESIGN § 11); none in a build without it, or with the relay off. */
  struct Store {
    /** Off by its setting (`node.store.enabled`); the rest is empty then. */
    bool on = true;
    /** Past its budget, or the disk at its reserve: nothing new fits. */
    bool full = false;
    uint64_t blobs = 0;
    uint64_t bytes = 0;
    /** The node's budget (`node.store.max_total_bytes`). */
    uint64_t budget_bytes = 0;
    /** The most one account holds, bytes (shown as a share: no names, no ids). */
    uint64_t largest_account_bytes = 0;
    uint64_t damaged_chunks = 0;
    uint64_t reports = 0;
    /** The node is reached only through public nodes: friends get blobs once their phone is punched to it. */
    bool reached_through_public_node = false;
  };
  std::optional<Store> store;

  /** When the relay ends, from its provider's end notice (Unix ms); none without one. */
  std::optional<int64_t> ends_at;

  /** Who the node talks to (HN009, HN010): its two settings and its parties; none while the mesh is down. */
  struct Outward {
    NodeOutward settings;
    NodePartiesView view;
  };
  std::optional<Outward> outward;
};

/** "2026-12-18 22:41 UTC" for a Unix ms time; empty when it can't be read. */
std::string UtcMinuteWords(int64_t unix_ms);

/** One line of the page: a heading's word and a sentence. */
struct OwnerStatusLine {
  /** "Up", "Kind", "In use", "Payment", "Store", "Ending" or "Talks to" (one per party, in order). */
  std::string heading;
  std::string text;
};

/** What the page says, in order (`now_ms`: Unix ms, for "for 3 hours"). */
std::vector<OwnerStatusLine> OwnerStatusLines(const NodeOwnerStatus& status, int64_t now_ms);

/**
 * The keys `/status` adds: `version`, `started_at_ms`, `update_due` (when one is), `in_use` (what can be read),
 * `payment` (on a relay with an owner: `price_minor`, `currency`, `can_take_payment`, `why_not`, `networks`), `store`
 * (on a relay with the store: `on`, `full`, `blobs`, `bytes`, `budget_bytes`, `largest_account_share`,
 * `damaged_chunks`, `reports`), `ends_at` (when its provider gave an end notice), and, while the mesh runs, `helpers`,
 * `listed`, `kind` and `parties` (AddNodeParties).
 */
void AddOwnerStatus(Object& into, const NodeOwnerStatus& status);

/**
 * The owner's status over Amp (pp-specs contracts/relay/OWNER_STATUS.md § `owner-status`): data only, built at
 * `now_ms`. `reach` is the mesh's verdict (ReachFactsFrom) with the owner's `answer` (ReachWordsFor); `evidence_at`
 * only on the direct and mapped paths. A value that can't be read now is left out. Nothing of other nodes, and no
 * sentence: `update_due` is whether one is due.
 */
Object OwnerStatusAnswer(const NodeOwnerStatus& status, const ReachFacts& reach, int64_t now_ms);

/** Whether the relay can take payment now, and why not (empty when it can, or when it is free). */
struct PaymentAnswer {
  bool can_take = true;
  std::string why_not;
};
PaymentAnswer PaymentAnswerFor(const NodeOwnerStatus::Payment& payment);

/**
 * A count since start (a mesh counter) turned into a count since 00:00 UTC: at the first reading of a new day the
 * last reading of the day before becomes the base. A process started today counts from 0. A counter that goes back
 * (its server restarted within this process) is taken as a restart: what it had counted is kept. Not thread-safe; its
 * owner locks.
 */
class NodeDayCount {
public:
  /** `started_at_ms`: when the counter was 0 (the process start), Unix ms. */
  explicit NodeDayCount(int64_t started_at_ms);
  /** The count today, given the count since start `total` read at `now_ms`. */
  uint64_t Today(uint64_t total, int64_t now_ms);

private:
  int64_t day_ = 0;
  /** The counted total at the day's start. */
  uint64_t base_ = 0;
  /** The counter's last reading, and what it counted before it last went back. */
  uint64_t last_ = 0;
  uint64_t carried_ = 0;
  uint64_t last_counted_ = 0;
};

} // namespace pp::node
