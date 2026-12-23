#include "node/ledger/CheckedLedger.h"

#include "LedgerSource.h"

#include "ledger/chain/AuthorityTrail.h"
#include "ledger/chain/ClientVerify.h"
#include "ledger/client/Client.h"
#include "ledger/common/BinaryPack.hpp"
#include "ledger/ledger/Ledger.h"
#include "ledger/network/HostedAmpRuntime.h"

#include "common/AtomicFileWrite.h"
#include "common/Logger.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <utility>

namespace pp::node::ledger {
using namespace ::pp::core;
namespace {

using LClient = ::pp::ledger::Client;
using LLedger = ::pp::ledger::Ledger;
using ::pp::ledger::AuthorityTrail;
using Certificate = ::pp::ledger::BeaconCertificate;
namespace verify = ::pp::ledger::verify;

constexpr std::chrono::milliseconds kRequestTimeout{5000};

auto Log() {
  return logging::getLogger("pp-node");
}

Error Fault(const CheckFault fault, std::string why) {
  return Error(static_cast<int32_t>(fault), std::move(why));
}

std::string Hex(const std::string& raw) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out;
  out.reserve(raw.size() * 2);
  for (const unsigned char c : raw) {
    out.push_back(kDigits[c >> 4]);
    out.push_back(kDigits[c & 0x0f]);
  }
  return out;
}

/** The certificate a `T_BEACON_CERT` record carries, read unchecked: to tell which record carries which. */
std::optional<Certificate> Claimed(const LLedger::Record& record) {
  if (record.type != LLedger::T_BEACON_CERT) {
    return std::nullopt;
  }
  auto tx = ::pp::ledger::utl::binaryUnpack<LLedger::TxBeaconCert>(record.data);
  Certificate claimed;
  if (!tx || !claimed.ltsFromString(tx.value().meta)) {
    return std::nullopt;
  }
  return claimed;
}

/**
 * What the reader keeps across starts (Options::kept, KeepingAt's file): the highest certificate's record and the
 * lowest tip of its generation, as `SignedTip` versioned bytes (empty: none).
 */
struct Kept {
  static constexpr uint32_t kVersion = 1;
  uint32_t version = kVersion;
  LLedger::Record certificate;
  std::string generation_tip;

  template <typename Archive>
  void serialize(Archive& ar) {
    ar & version & certificate & generation_tip;
  }
};

/** One checked block, kept small: what counting, admission and the links need. */
struct Held {
  uint64_t height = 0;
  uint64_t slot = 0;
  std::string hash;
  std::string previous_hash;
  int64_t final_at = 0;
  /** Transfers to each account scanned in this block (none listed: none to it). */
  std::map<uint64_t, std::vector<ChainTransfer>> to;
};

/** `block` is the one `hash` names at `height`: its hash recomputed from its header, its records the ones it commits. */
Roe<void> CheckBlock(const LLedger::ChainNode& block, const uint64_t height, const std::string& hash) {
  LClient::SignedTip named;
  named.height = height;
  named.blockHash = hash;
  if (auto ok = verify::checkBlocksUnderTip(named, {block}); !ok) {
    return Error(ok.error().message);
  }
  return {};
}

void Scan(const LLedger::ChainNode& block, const uint64_t account, const size_t max_meta, Held& held) {
  std::vector<ChainTransfer> found;
  for (const auto& t : verify::transfersTo(block, account)) {
    found.push_back(ChainTransfer{.height = t.height,
                                  .index = t.index,
                                  .is_transfer = t.type == LLedger::T_DEFAULT,
                                  .token_id = t.tokenId,
                                  .amount = t.amount,
                                  .meta = t.meta.size() <= max_meta ? t.meta : std::string(),
                                  .final_at = t.finalAt});
  }
  if (found.empty()) {
    held.to.erase(account);
  } else {
    held.to[account] = std::move(found);
  }
}

Held Compact(const LLedger::ChainNode& block, const std::set<uint64_t>& accounts, const size_t max_meta) {
  Held held{.height = block.block.index,
            .slot = block.block.slot,
            .hash = block.hash,
            .previous_hash = block.block.previousHash,
            .final_at = block.block.finalAt,
            .to = {}};
  for (const uint64_t account : accounts) {
    Scan(block, account, max_meta, held);
  }
  return held;
}

/** A tip a node showed, verified: its block checked under it, and the authority replayed up to it. */
struct Candidate {
  size_t node = 0;
  LClient::SignedTip tip;
  LLedger::ChainNode block;
  std::optional<AuthorityTrail> trail;
  /** The highest beacon certificate it showed: in force at its tip, or held out of band. */
  Certificate certificate;
  /** The signed record that carries it (`T_BEACON_CERT`); none at generation 1, which genesis carries. */
  std::optional<LLedger::Record> certificate_record;
  /** The lowest tip of the highest generation the node knows (`STATUS.generationTip`, B038), unchecked. */
  std::optional<LClient::SignedTip> generation_tip;
  /** The statement of the final block the node served beside its tip (FN010), unchecked; none when none was. */
  std::optional<LClient::SignedFinal> statement;
  /** The beacon's statement of the final block served beside the tip (FN010), once it verified: none if none was. */
  std::optional<std::optional<verify::NamedFinal>> named;
};

/** A walk down from a verified tip to the held blocks: the blocks so far, the tip's first. */
struct WalkState {
  Candidate from;
  std::set<uint64_t> accounts;
  std::vector<Held> down;
};

} // namespace

std::optional<CheckFault> FaultOf(const Error& error) {
  if (error.code >= static_cast<int32_t>(CheckFault::kUnreachable) &&
      error.code <= static_cast<int32_t>(CheckFault::kCatchingUp)) {
    return static_cast<CheckFault>(error.code);
  }
  return std::nullopt;
}

struct CheckedLedger::Impl {
  Options options;
  std::vector<std::unique_ptr<LedgerSource>> nodes;
  std::function<void()> on_close;

  mutable std::timed_mutex mu;
  bool closed = false;
  /** Set by Close before it waits: a read under way stops at its next block. */
  std::atomic<bool> stopping{false};
  size_t current = 0;

  std::optional<LLedger::ChainNode> genesis; // block 0, checked against the card
  std::optional<LClient::SignedTip> tip;     // the newest verified tip
  uint64_t tip_slot = 0;
  uint64_t generation = 0; // the highest generation a verified tip had
  /**
   * The highest beacon certificate any read showed, whether or not a tip was taken in that read. Every later trail is
   * bounded by it, so a node can't leave a newer certificate out of its authority proof to have a superseded key's tips
   * taken.
   */
  std::optional<Certificate> certificate;
  /** The record that carries `certificate`. */
  std::optional<LLedger::Record> certificate_record;
  /**
   * The lowest tip of `certificate`'s generation any read showed, signed by its key (B038): handed to every trail
   * that holds the certificate before a block commits it, which then refuses an older generation's tip at its height
   * and above. Dropped with the certificate.
   */
  std::optional<LClient::SignedTip> generation_tip;
  /** The bytes last handed to `keep`, or read from `kept`. */
  std::string saved;
  /**
   * The certificate held before the start (Options::kept), not trusted as it stands: each read tries it under every
   * trail shown until one takes it, or a certificate that supersedes it is held or shown (it is old then, and goes).
   * `loaded_claimed` is read from the record unchecked, only to tell when it is old and which certificate the kept
   * tip goes with.
   */
  std::optional<LLedger::Record> loaded;
  Certificate loaded_claimed;
  bool loaded_said = false;
  /** The generation tip kept before the start, unchecked: taken once its certificate is held (TakeGenerationTip). */
  std::optional<LClient::SignedTip> loaded_tip;
  int64_t genesis_time = 0;
  uint64_t slot_s = 0;
  uint64_t heartbeat_s = 0;
  /** Checked blocks, consecutive, the lowest first; every hash linked up to the tip. */
  std::deque<Held> run;
  std::optional<uint64_t> final_height;
  /** Accounts scanned, each in every held block from its height up. */
  std::map<uint64_t, uint64_t> scanned_from;
  std::optional<WalkState> walk;
  std::optional<std::string> doubt;
  uint64_t behind_total = 0;
  uint64_t final_refused_total = 0;
  bool final_stated = false;
  /** The beacon generation a refused statement was last logged for: logged once a generation. */
  std::optional<uint64_t> refused_logged;
  /** The nodes, with the beacon generation, a statement that doesn't verify was logged for. */
  std::set<std::pair<size_t, uint64_t>> unverified_logged;
  std::set<size_t> behind_logged;
  /**
   * Per account, each lowest block a read needed (its `from` - 1) and when it was last asked for, by the clock. One
   * caller's read never replaces another's: each block asked for is kept until nobody asked for it for kAskedKeepS.
   */
  std::map<uint64_t, std::map<uint64_t, int64_t>> asked;
  /** Per catch-up under way, what it had left to read and how many calls in a row it made no progress. */
  std::map<std::string, std::pair<uint64_t, int>> progress;

  /** The last status, readable while a read holds `mu`. */
  struct Snapshot {
    CheckedStatus status;
    int64_t slot_start = 0;
  };
  mutable std::mutex status_mu;
  std::optional<Snapshot> snapshot;

  /** What one call may fetch, and until when. */
  struct Budget {
    size_t blocks = 0;
    std::chrono::steady_clock::time_point until;
  };
  /** The time the call under way may take: a watcher's read, or a quote's glance. Set by each public call. */
  std::chrono::milliseconds call_time{0};
  Budget NewBudget() const { return Budget{options.blocks_per_call, std::chrono::steady_clock::now() + call_time}; }
  /** Whether a call that has fetched `fetched` blocks must stop here: at least one is fetched, unless stopping. */
  bool Spent(const Budget& budget, const size_t fetched) const {
    return stopping || (fetched > 0 && (fetched >= budget.blocks || std::chrono::steady_clock::now() >= budget.until));
  }

  /**
   * A catch-up's `remaining` after a call: no progress kStallsBeforeFailure calls in a row is a failure, said, not a
   * catch-up for ever.
   */
  Roe<void> Progress(const std::string& what, const uint64_t remaining) {
    auto [it, added] = progress.try_emplace(what, std::numeric_limits<uint64_t>::max(), 0);
    auto& [left, stalls] = it->second;
    if (remaining < left) {
      left = remaining;
      stalls = 0;
      return {};
    }
    if (++stalls < kStallsBeforeFailure) {
      return {};
    }
    progress.erase(it);
    return Fault(CheckFault::kUnreachable, "reading " + what + " makes no progress (" + std::to_string(remaining) +
                                               " blocks to go after " + std::to_string(kStallsBeforeFailure) +
                                               " reads)");
  }

  int64_t Now() const {
    if (options.clock_s) {
      return options.clock_s();
    }
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
  }

  size_t Next(const size_t i) const { return (i + 1) % nodes.size(); }

  Held* At(const uint64_t height) {
    if (run.empty() || height < run.front().height || height > run.back().height) {
      return nullptr;
    }
    return &run[height - run.front().height];
  }

  int64_t SlotStart(const uint64_t slot) const { return genesis_time + static_cast<int64_t>(slot * slot_s); }

  std::set<uint64_t> Accounts() const {
    std::set<uint64_t> out;
    for (const auto& [account, _] : scanned_from) {
      out.insert(account);
    }
    return out;
  }

  /** Block 0 from `node`, checked against the card's genesis hash, once. */
  Roe<void> Genesis(LedgerSource& node) {
    if (genesis) {
      return {};
    }
    auto block = node.Block(0);
    if (!block) {
      return Fault(CheckFault::kUnreachable, node.Name() + ": block 0: " + block.error().message);
    }
    if (auto ok = verify::checkGenesis(block.value(), options.genesis_hash); !ok) {
      return Fault(CheckFault::kWrongNetwork, node.Name() + " serves another block 0 than the card's for " +
                                                  options.network_id + ": " + ok.error().message);
    }
    genesis = std::move(block.value());
    return {};
  }

  /**
   * `node`'s tip with its block under it and the authority replayed from block 0 up to it; the tip itself is verified
   * by Bounded, once every node read has shown its highest certificate.
   */
  Roe<Candidate> Proven(const size_t i) {
    LedgerSource& node = *nodes[i];
    if (auto ok = Genesis(node); !ok) {
      return ok.error();
    }
    auto state = node.BeaconState();
    if (!state) {
      return Fault(CheckFault::kUnreachable, node.Name() + ": " + state.error().message);
    }
    if (state.value().networkId != options.network_id) {
      return Fault(CheckFault::kWrongNetwork,
                   node.Name() + " serves network " + state.value().networkId + ", not " + options.network_id);
    }
    if (!state.value().signedTip) {
      return Fault(CheckFault::kUnreachable, node.Name() + " shows no signed tip");
    }
    Candidate c;
    c.node = i;
    c.tip = *state.value().signedTip;
    c.statement = state.value().signedFinal;
    c.generation_tip = state.value().generationTip;
    if (c.tip.networkId != options.network_id) {
      return Fault(CheckFault::kWrongNetwork, node.Name() + " shows a tip of network " + c.tip.networkId);
    }
    if (c.tip.generation < generation) {
      return Fault(CheckFault::kUnreachable, node.Name() + " shows a tip of beacon generation " +
                                                 std::to_string(c.tip.generation) + ", older than " +
                                                 std::to_string(generation) + " this relay verified");
    }
    auto block = node.Block(c.tip.height);
    if (!block) {
      return Fault(CheckFault::kUnreachable,
                   node.Name() + ": block " + std::to_string(c.tip.height) + ": " + block.error().message);
    }
    if (auto ok = CheckBlock(block.value(), c.tip.height, c.tip.blockHash); !ok) {
      return Fault(CheckFault::kUnreachable, node.Name() + " served a block " + std::to_string(c.tip.height) +
                                                 " that is not its tip's: " + ok.error().message);
    }
    c.block = std::move(block.value());
    auto proof = node.AuthorityProof(c.tip.height);
    if (!proof) {
      return Fault(CheckFault::kUnreachable, node.Name() + ": authority proof: " + proof.error().message);
    }
    auto trail = verify::authorityAt(*genesis, options.genesis_hash, proof.value(), c.tip.height, c.block.block.epoch);
    if (!trail) {
      return Fault(CheckFault::kUnreachable,
                   node.Name() + ": an authority proof that does not check: " + trail.error().message);
    }
    c.certificate = trail.value().beacon();
    if (c.certificate.generation > 1) {
      // The certificate in force came in the proof: the record in it of that generation.
      for (auto it = proof.value().steps.rbegin(); it != proof.value().steps.rend(); ++it) {
        const auto claimed = Claimed(it->record);
        if (claimed && claimed->generation == c.certificate.generation) {
          c.certificate_record = it->record;
          break;
        }
      }
    }
    if (state.value().certificate) {
      // A later certificate the node holds out of band bounds what a superseded key may still sign. One that doesn't
      // check (not admin-signed, not higher) is simply not taken.
      if (auto seen = trail.value().acceptOutOfBand(*state.value().certificate)) {
        c.certificate = seen.value();
        c.certificate_record = *state.value().certificate;
      }
    }
    c.trail.emplace(std::move(trail.value()));
    return c;
  }

  /**
   * `c`'s tip verified against its trail bounded by `highest`, the highest certificate this relay holds or any node in
   * this read showed: a node can't leave a newer certificate out of its proof to have a superseded key's tip taken.
   */
  Roe<void> Bounded(Candidate& c, const std::optional<Certificate>& highest) {
    const bool out_of_band = c.certificate.generation > c.trail->beacon().generation;
    if (highest && (highest->generation > c.certificate.generation ||
                    (out_of_band && AuthorityTrail::replaces(c.certificate, *highest)))) {
      c.trail->setSeenCertificate(highest);
      c.certificate = *highest;
    }
    // B038: a certificate held before a block commits it bounds the generation before it from the lowest tip of its
    // own. A tip the trail refuses (signed for another certificate of the generation) is simply not taken.
    const auto& seen = c.trail->seenCertificate();
    if (generation_tip && seen && seen->generation > c.trail->beacon().generation &&
        seen->generation == generation_tip->generation) {
      static_cast<void>(c.trail->acceptGenerationTip(*generation_tip));
    }
    if (auto ok = c.trail->verifyTip(c.tip); !ok) {
      return Fault(CheckFault::kUnreachable,
                   nodes[c.node]->Name() + " shows a tip that does not verify: " + std::string(ok.error().message));
    }
    if (c.statement) {
      // The beacon's statement of the final block (FN010), checked against the tip and its key. One that doesn't
      // verify is this node's to answer for, not the beacon's: it is dropped, and FN009 stands.
      auto named = verify::finalOfTip(*c.trail, c.tip, *c.statement);
      if (named) {
        c.named = named.value();
      } else if (unverified_logged.emplace(c.node, c.tip.generation).second) {
        // Said once per node and generation, as a refused statement is: a node that keeps serving one says it once.
        Log().warning << "ledger " << options.network_id << ": " << nodes[c.node]->Name()
                      << " served a final block statement for tip " << c.tip.height
                      << " that does not verify; not taken (said once for this node and generation): "
                      << named.error().message;
      }
    }
    return {};
  }

  /**
   * Walks down from the walk's tip, a bounded part, until it meets the held blocks (or, with none held, a block the
   * tip shows final, or block 0). True once joined; false to go on in the next call.
   */
  Roe<bool> WalkDown() {
    auto& w = *walk;
    LedgerSource& node = *nodes[w.from.node];
    const int64_t tip_time = w.from.trail->config().genesisTime +
                             static_cast<int64_t>(w.from.block.block.slot * w.from.trail->config().slotDuration);
    const Budget budget = NewBudget();
    const std::string what = "the blocks under tip " + std::to_string(w.from.tip.height);
    for (size_t fetched = 0;;) {
      const Held& low = w.down.back();
      if (run.empty()) {
        if (low.final_at <= tip_time || low.height == 0) {
          break; // the start: from the tip down to the final block
        }
      } else if (low.height == 0) {
        doubt = "the chain under the beacon's tip " + std::to_string(w.from.tip.height) + " (from " + node.Name() +
                ") reaches block 0 without meeting the blocks this relay read as final";
        progress.erase(what);
        walk.reset();
        return Fault(CheckFault::kInDoubt, *doubt);
      } else if (low.height <= run.back().height + 1) {
        const Held* below = At(low.height - 1);
        if (below && below->hash == low.previous_hash) {
          break; // joined
        }
        if (!below || (final_height && low.height - 1 <= *final_height)) {
          doubt = "the chain under the beacon's tip " + std::to_string(w.from.tip.height) + " (from " + node.Name() +
                  ") does not hold block " + std::to_string(low.height - 1) + " this relay read as final";
          progress.erase(what);
          walk.reset();
          return Fault(CheckFault::kInDoubt, *doubt);
        }
        // A block above the final one was dropped: walk on down to where the chains meet.
      }
      if (Spent(budget, fetched)) {
        const uint64_t floor = run.empty() ? 0 : run.back().height;
        if (auto moving = Progress(what, low.height - std::min(low.height, floor)); !moving) {
          walk.reset();
          return moving.error();
        }
        return false;
      }
      const uint64_t height = low.height - 1;
      auto block = node.Block(height);
      if (!block) {
        // The blocks walked so far stand by their hashes: the next node goes on from here.
        w.from.node = Next(w.from.node);
        current = w.from.node;
        return Fault(CheckFault::kUnreachable,
                     node.Name() + ": block " + std::to_string(height) + ": " + block.error().message);
      }
      if (auto ok = CheckBlock(block.value(), height, low.previous_hash); !ok) {
        w.from.node = Next(w.from.node);
        current = w.from.node;
        return Fault(CheckFault::kUnreachable, node.Name() + " served a block " + std::to_string(height) +
                                                   " that is not the one under block " + std::to_string(low.height) +
                                                   ": " + ok.error().message);
      }
      w.down.push_back(Compact(block.value(), w.accounts, options.max_meta));
      ++fetched;
    }
    progress.erase(what);
    if (w.down.back().height == 0 && w.down.back().hash != options.genesis_hash) {
      walk.reset();
      current = Next(current);
      return Fault(CheckFault::kWrongNetwork, node.Name() + "'s chain starts at another block 0 than the card's");
    }
    Join();
    return true;
  }

  /** The walk's blocks join the held ones; its tip and authority are the chain's from here. */
  void Join() {
    WalkState w = std::move(*walk);
    walk.reset();
    const uint64_t low = w.down.back().height;
    while (!run.empty() && run.back().height >= low) {
      run.pop_back(); // above the final block, dropped by the chain under the new tip
    }
    for (auto it = w.down.rbegin(); it != w.down.rend(); ++it) {
      run.push_back(std::move(*it));
    }
    for (auto& [account, from] : scanned_from) {
      // The walk's blocks are scanned for the accounts it knew; any other is scanned again when asked.
      from = w.accounts.contains(account) ? std::min(from, low) : run.back().height + 1;
    }
    const auto& config = w.from.trail->config();
    genesis_time = config.genesisTime;
    slot_s = config.slotDuration;
    heartbeat_s = config.heartbeatSlots * config.slotDuration;
    tip = w.from.tip;
    tip_slot = w.from.block.block.slot;
    generation = std::max(generation, tip->generation);
    // The certificate was held by the Start that took this tip (Hold), the highest of that read.
    // FN009, over the held links: the highest block whose finalAt is at or before the tip's slot start. finalAt
    // never falls up the chain (FN007), so it is the last such block.
    const int64_t tip_time = SlotStart(tip_slot);
    const std::optional<uint64_t> before = final_height;
    const Held* by_headers = nullptr;
    for (auto it = run.rbegin(); it != run.rend(); ++it) {
      if (it->final_at <= tip_time) {
        by_headers = &*it;
        if (!final_height || it->height > *final_height) {
          final_height = it->height;
        }
        break;
      }
    }
    // FN010: the beacon's statement, served beside the tip, names the same block by the same rule. It is taken as a
    // check: on a match the final block is stated; a statement the beacon's key signed that names another block is
    // refused, said and counted (a fault of the key, as pp-ledger's relays treat it), and FN009's block stands.
    final_stated = false;
    if (w.from.named) {
      const std::optional<verify::NamedFinal>& named = *w.from.named;
      const bool same = named ? (by_headers && by_headers->height == named->height && by_headers->hash == named->hash &&
                                 by_headers->slot == named->slot)
                              : by_headers == nullptr;
      if (same) {
        final_stated = true;
      } else {
        ++final_refused_total;
        if (refused_logged != tip->generation) {
          refused_logged = tip->generation;
          Log().error << "ledger " << options.network_id << ": the beacon (generation " << tip->generation
                      << ") signed a statement naming "
                      << (named ? "block " + std::to_string(named->height) : std::string("no block"))
                      << " final under tip " << tip->height << "; this relay's headers give "
                      << (by_headers ? "block " + std::to_string(by_headers->height) : std::string("none"))
                      << ". Refused; the headers' block is taken. Report it to whoever holds the beacon's key.";
        }
      }
    }
    // The blocks below the last final one read are done with, except what a reader asked for lately: a cursor
    // further down keeps what is read for it until nobody asked for it for kAskedKeepS.
    uint64_t keep = before.value_or(run.front().height);
    const int64_t now = Now();
    for (auto account = asked.begin(); account != asked.end();) {
      std::erase_if(account->second, [&](const auto& entry) { return now - entry.second > kAskedKeepS; });
      if (account->second.empty()) {
        account = asked.erase(account);
        continue;
      }
      keep = std::min(keep, account->second.begin()->first);
      ++account;
    }
    while (run.size() > 1 && run.front().height < keep) {
      run.pop_front();
    }
    for (auto& [_, from] : scanned_from) {
      from = std::max(from, run.front().height);
    }
  }

  CheckedStatus Status() const {
    return CheckedStatus{.tip_height = tip ? tip->height : 0,
                         .tip_age_s = tip ? Now() - SlotStart(tip_slot) : 0,
                         .final_height = final_height,
                         .heartbeat_s = heartbeat_s,
                         .behind_total = behind_total,
                         .final_stated = final_stated,
                         .final_refused_total = final_refused_total};
  }

  Roe<CheckedStatus> Follow() {
    if (doubt) {
      return Fault(CheckFault::kInDoubt, *doubt);
    }
    if (!walk) {
      if (auto started = Start(); !started) {
        return started.error();
      }
    }
    if (walk) {
      auto walked = WalkDown();
      if (!walked) {
        return walked.error();
      }
      if (!walked.value()) {
        const uint64_t to = run.empty() ? 0 : run.back().height;
        return Fault(CheckFault::kCatchingUp, "reading the blocks under tip " + std::to_string(walk->from.tip.height) +
                                                  ", down to " + std::to_string(walk->down.back().height) + " of " +
                                                  std::to_string(to));
      }
    }
    if (!tip) {
      return Fault(CheckFault::kUnreachable, "no ledger node has shown a tip that verifies");
    }
    const CheckedStatus last = Status();
    {
      const std::lock_guard<std::mutex> lock(status_mu);
      snapshot = Snapshot{.status = last, .slot_start = SlotStart(tip_slot)};
    }
    // A network with no heartbeat can't be told stale: only the comparison between nodes holds there.
    if (heartbeat_s > 0 && last.tip_age_s > static_cast<int64_t>(heartbeat_s) + kStaleMarginS) {
      return Fault(CheckFault::kStale, "no ledger node shows a signed tip newer than " +
                                           std::to_string(last.tip_age_s) + " s (block " + std::to_string(tip->height) +
                                           "); the heartbeat is " + std::to_string(heartbeat_s) + " s");
    }
    return last;
  }

  /**
   * The certificate held before the start, tried under each trail of this read as one a node shows out of band
   * (acceptOutOfBand): the first that takes it holds it. Not one node's to drop: a node whose proof stops short of the
   * admin set that signed it can't take it, and another's may. It stays for later reads until one takes it or it is
   * old. One that never checks bounds nothing and costs a check per node per read; it is said once. Never a stop.
   */
  void TryLoaded(std::vector<Candidate>& found) {
    // Old once a tip of its generation verified (on chain then), or a certificate it would not raise is in hand.
    bool old = generation >= loaded_claimed.generation || (certificate && !Raises(*certificate, loaded_claimed));
    for (const auto& c : found) {
      old = old || !Raises(c.certificate, loaded_claimed);
    }
    if (old) {
      // Found again, or a later one is in hand. The file moves on in this read's Hold: what makes the kept one old is
      // a certificate a node shows here, and a committed one carries its cutover (the block before its commit), so it
      // supersedes a pending one of its generation, kept or held.
      loaded.reset();
      return;
    }
    std::string why;
    for (auto& c : found) {
      auto seen = c.trail->acceptOutOfBand(*loaded);
      if (seen) {
        c.certificate = seen.value();
        c.certificate_record = std::move(*loaded);
        loaded.reset();
        return;
      }
      why += (why.empty() ? "" : "; ") + nodes[c.node]->Name() + ": " + std::string(seen.error().message);
    }
    if (!loaded_said) {
      loaded_said = true;
      Log().warning << "ledger " << options.network_id << ": the beacon certificate (generation "
                    << loaded_claimed.generation
                    << ") kept from before the start is not taken under the authority read so "
                    << "far (" << why << "); tried again on later reads";
    }
  }

  /**
   * Whether `offered` is held over `held`: of a higher generation, or at one generation a cutover certificate over
   * one without (B039) while no verified tip has that generation (a block committed it then: the chain's stands).
   */
  bool Raises(const Certificate& held, const Certificate& offered) const {
    return offered.generation > held.generation ||
           (held.generation > generation && AuthorityTrail::replaces(held, offered));
  }

  /** `seen` held when it raises the held certificate; the generation tip goes with the one it replaces. */
  void Hold(const Certificate& seen, const std::optional<LLedger::Record>& record) {
    if (certificate && !Raises(*certificate, seen)) {
      return;
    }
    certificate = seen;
    certificate_record = record;
    generation_tip.reset();
    if (loaded_tip) {
      if (seen.ltsToString() == loaded_claimed.ltsToString()) {
        const LClient::SignedTip kept = *loaded_tip;
        loaded_tip.reset();
        TakeGenerationTip(kept);
      } else if (seen.generation > loaded_tip->generation) {
        loaded_tip.reset();
      }
    }
    Save();
  }

  /**
   * `t` taken as the generation tip (B038) when it is of the held certificate's generation, this network's, lower than
   * the one held, and signed by the certificate's key. The block it names is not checked: the signature is the
   * bound. A tip that isn't is simply not taken.
   */
  void TakeGenerationTip(const LClient::SignedTip& t) {
    if (!certificate || certificate->generation < 2 || t.generation != certificate->generation ||
        t.networkId != options.network_id || (generation_tip && generation_tip->height <= t.height) ||
        !t.verify(certificate->publicKey)) {
      return;
    }
    generation_tip = t;
    Save();
  }

  /**
   * The certificate's record and the generation tip handed to `keep` when they changed since last kept. Never while
   * the certificate kept before the start is pending and would raise the one held: the file doesn't go down, so a
   * start before a node takes it still has it (and its tip). The cost: one that never checks again keeps the file as
   * it is until a certificate of its generation or above is held.
   */
  void Save() {
    if (!certificate_record || !options.keep || (loaded && (!certificate || Raises(*certificate, loaded_claimed)))) {
      return;
    }
    Kept kept;
    kept.certificate = *certificate_record;
    kept.generation_tip = generation_tip ? generation_tip->ltsToString() : std::string();
    std::string bytes = ::pp::ledger::utl::binaryPack(kept);
    if (bytes == saved) {
      return;
    }
    saved = std::move(bytes);
    options.keep(saved);
  }

  /** The tips the current node and the next show, verified; a walk starts from the highest that is news. */
  Roe<void> Start() {
    std::vector<Candidate> found;
    std::vector<std::string> why;
    bool all_wrong_network = true;
    const size_t first = current;
    const size_t asks = nodes.size() > 1 ? 2 : 1;
    for (size_t k = 0; k < asks; ++k) {
      const size_t i = (first + k) % nodes.size();
      auto c = Proven(i);
      if (c) {
        found.push_back(std::move(c.value()));
        continue;
      }
      why.push_back(c.error().message);
      all_wrong_network = all_wrong_network && FaultOf(c.error()) == CheckFault::kWrongNetwork;
      if (i == current) {
        current = Next(current);
      }
    }
    if (loaded && !found.empty()) { // with no authority read, nothing to try it under
      TryLoaded(found);
    }
    // Every tip is bounded by the highest certificate among the held one and all those read, and none of a lower
    // generation than the highest verified in this read is taken.
    std::optional<Certificate> highest = certificate;
    const Candidate* shown = nullptr;
    for (const auto& c : found) {
      if (!highest || Raises(*highest, c.certificate)) {
        highest = c.certificate;
        shown = &c;
      }
    }
    // Held whether or not a tip is taken below: a certificate checks on its own (from block 0, or admin-signed out of
    // band), so one shown beside tips that are all refused still bounds the reads after, when that node isn't asked.
    if (shown) {
      Hold(shown->certificate, shown->certificate_record);
    }
    // B038: every tip read counts toward the lowest of the held certificate's generation, the ones served as such
    // (`STATUS.generationTip`) and the tips themselves.
    for (const auto& c : found) {
      if (c.generation_tip) {
        TakeGenerationTip(*c.generation_tip);
      }
      TakeGenerationTip(c.tip);
    }
    uint64_t top_generation = generation;
    std::erase_if(found, [&](Candidate& c) {
      auto ok = Bounded(c, highest);
      if (!ok) {
        why.push_back(ok.error().message);
        all_wrong_network = false;
        if (c.node == current) {
          current = Next(current);
        }
        return true;
      }
      top_generation = std::max(top_generation, c.tip.generation);
      return false;
    });
    std::erase_if(found, [&](const Candidate& c) {
      if (c.tip.generation >= top_generation) {
        return false;
      }
      why.push_back(nodes[c.node]->Name() + " shows a tip of beacon generation " + std::to_string(c.tip.generation) +
                    ", older than " + std::to_string(top_generation) + " another node showed");
      all_wrong_network = false;
      if (c.node == current) {
        current = Next(current);
      }
      return true;
    });
    if (found.empty()) {
      std::string text;
      for (const auto& w : why) {
        text += (text.empty() ? "" : "; ") + w;
      }
      return Fault(all_wrong_network ? CheckFault::kWrongNetwork : CheckFault::kUnreachable, text);
    }
    // Two tips of one generation at one height naming different blocks: the beacon signed twice. The relay holds that
    // itself, from verified tips, and stops.
    std::vector<LClient::SignedTip> tips;
    for (const auto& c : found) {
      tips.push_back(c.tip);
    }
    if (tip) {
      tips.push_back(*tip);
    }
    for (size_t a = 0; a < tips.size(); ++a) {
      for (size_t b = a + 1; b < tips.size(); ++b) {
        if (tips[a].height == tips[b].height && tips[a].generation == tips[b].generation &&
            tips[a].blockHash != tips[b].blockHash) {
          doubt = "the beacon signed two blocks at height " + std::to_string(tips[a].height) + " (" +
                  Hex(tips[a].blockHash).substr(0, 16) + ", " + Hex(tips[b].blockHash).substr(0, 16) + ")";
          return Fault(CheckFault::kInDoubt, *doubt);
        }
      }
    }
    // A node 30 slots or more behind the highest verified tip is skipped for this read.
    uint64_t highest_slot = tip ? tip_slot : 0;
    for (const auto& c : found) {
      highest_slot = std::max(highest_slot, c.block.block.slot);
    }
    std::erase_if(found, [&](const Candidate& c) {
      if (c.block.block.slot + kBehindSlots > highest_slot) {
        behind_logged.erase(c.node);
        return false;
      }
      ++behind_total;
      if (behind_logged.insert(c.node).second) {
        Log().warning << "ledger " << options.network_id << ": node " << nodes[c.node]->Name() << " is "
                      << (highest_slot - c.block.block.slot) << " slots behind the newest verified tip; skipped";
      }
      return true;
    });
    auto best = std::max_element(found.begin(), found.end(),
                                 [](const Candidate& a, const Candidate& b) { return a.tip.height < b.tip.height; });
    if (best == found.end() || (tip && best->tip.height <= tip->height)) {
      // Nothing newer than what is held: the next read asks the next pair, so a third node is reached when two
      // stopped advancing.
      current = Next(current);
      return {};
    }
    WalkState w{.from = std::move(*best), .accounts = Accounts(), .down = {}};
    w.down.push_back(Compact(w.from.block, w.accounts, options.max_meta));
    walk = std::move(w);
    return {};
  }

  /**
   * Scans `account` in the held blocks from `from` up (each fetched again and checked against its held hash), a
   * bounded part a call, from the top down. True once done.
   */
  Roe<bool> ScanAccount(const uint64_t account, const uint64_t from) {
    auto [it, added] = scanned_from.try_emplace(account, run.back().height + 1);
    LedgerSource& node = *nodes[current];
    const Budget budget = NewBudget();
    const std::string what = "account " + std::to_string(account) + "'s transfers";
    for (size_t fetched = 0; it->second > std::max(from, run.front().height); ++fetched) {
      if (Spent(budget, fetched)) {
        if (auto moving = Progress(what, it->second - std::max(from, run.front().height)); !moving) {
          return moving.error();
        }
        return false;
      }
      const uint64_t height = it->second - 1;
      Held& held = *At(height);
      auto block = node.Block(height);
      if (!block) {
        current = Next(current);
        return Fault(CheckFault::kUnreachable,
                     node.Name() + ": block " + std::to_string(height) + ": " + block.error().message);
      }
      if (auto ok = CheckBlock(block.value(), height, held.hash); !ok) {
        current = Next(current);
        return Fault(CheckFault::kUnreachable, node.Name() + " served a block " + std::to_string(height) +
                                                   " that is not the one held: " + ok.error().message);
      }
      Scan(block.value(), account, options.max_meta, held);
      it->second = height;
    }
    progress.erase(what);
    return true;
  }

  /** Fetches the blocks below the held ones down to `height`, each linked down from the one above. True once done. */
  Roe<bool> ExtendDown(const uint64_t height, const uint64_t account) {
    LedgerSource& node = *nodes[current];
    std::set<uint64_t> accounts = Accounts();
    accounts.insert(account);
    const uint64_t old_front = run.front().height;
    const Budget budget = NewBudget();
    for (size_t fetched = 0; run.front().height > height; ++fetched) {
      if (Spent(budget, fetched)) {
        break;
      }
      const uint64_t below = run.front().height - 1;
      auto block = node.Block(below);
      if (!block) {
        current = Next(current);
        return Fault(CheckFault::kUnreachable,
                     node.Name() + ": block " + std::to_string(below) + ": " + block.error().message);
      }
      if (auto ok = CheckBlock(block.value(), below, run.front().previous_hash); !ok) {
        current = Next(current);
        return Fault(CheckFault::kUnreachable, node.Name() + " served a block " + std::to_string(below) +
                                                   " that is not the one under block " + std::to_string(below + 1) +
                                                   ": " + ok.error().message);
      }
      run.push_front(Compact(block.value(), accounts, options.max_meta));
    }
    for (const uint64_t a : accounts) {
      auto [it, added] = scanned_from.try_emplace(a, run.back().height + 1);
      if (added) {
        // Scanned in the new blocks only; the held ones above them are scanned when it is asked for.
        it->second = run.back().height + 1;
      } else if (it->second == old_front) {
        it->second = run.front().height; // contiguous down to the new lowest block
      }
    }
    if (run.front().height == 0 && run.front().hash != options.genesis_hash) {
      return Fault(CheckFault::kWrongNetwork, node.Name() + "'s chain starts at another block 0 than the card's");
    }
    const std::string what = "the blocks down to " + std::to_string(height);
    if (run.front().height > height) {
      if (auto moving = Progress(what, run.front().height - height); !moving) {
        return moving.error();
      }
      return false;
    }
    progress.erase(what);
    return true;
  }

  /** `account` by a proof against a checked block's state root, from the current node, else the next. */
  Roe<bool> AccountExists(const uint64_t account) {
    if (doubt) {
      return Fault(CheckFault::kInDoubt, *doubt);
    }
    if (walk) {
      // The walk is the watcher's to read (or a glance's, in its short part): a caller here doesn't wait for it.
      return Fault(CheckFault::kCatchingUp, "reading the blocks under a new tip first");
    }
    if (!tip) {
      if (auto followed = Follow(); !followed && FaultOf(followed.error()) != CheckFault::kStale) {
        return followed.error();
      }
    }
    std::vector<std::string> why;
    for (size_t k = 0; k < nodes.size(); ++k) {
      const size_t i = (current + k) % nodes.size();
      LedgerSource& node = *nodes[i];
      auto proof = node.AccountProof(account);
      if (!proof) {
        why.push_back(node.Name() + ": " + proof.error().message);
        continue;
      }
      const uint64_t at = proof.value().blockId;
      if (!At(at) && !run.empty() && at > run.back().height) {
        // A proof of a block newer than the tip held: follow the chain to it first.
        if (auto followed = Follow(); !followed && FaultOf(followed.error()) != CheckFault::kStale) {
          return followed.error();
        }
      }
      const Held* held = At(at);
      if (!held) {
        why.push_back(node.Name() + " proves account " + std::to_string(account) + " at block " + std::to_string(at) +
                      ", not one this relay checked");
        continue;
      }
      if (!run.empty() && held->slot + kBehindSlots <= run.back().slot) {
        why.push_back(node.Name() + " proves account " + std::to_string(account) + " at block " + std::to_string(at) +
                      ", " + std::to_string(kBehindSlots) + " or more slots under the checked tip");
        continue;
      }
      const std::string hash = held->hash;
      auto block = node.Block(at);
      if (!block) {
        why.push_back(node.Name() + ": block " + std::to_string(at) + ": " + block.error().message);
        continue;
      }
      if (auto ok = CheckBlock(block.value(), at, hash); !ok) {
        why.push_back(node.Name() + " served a block " + std::to_string(at) +
                      " that is not the one checked: " + ok.error().message);
        continue;
      }
      auto proven = verify::checkAccountProof(block.value().block, proof.value(), account);
      if (!proven) {
        why.push_back(node.Name() + " gave a proof of account " + std::to_string(account) +
                      " that does not check: " + proven.error().message);
        continue;
      }
      current = i;
      return proven.value().wallet.has_value();
    }
    current = Next(current);
    std::string text;
    for (const auto& w : why) {
      text += (text.empty() ? "" : "; ") + w;
    }
    return Fault(CheckFault::kUnreachable, text);
  }

  Roe<ChainTransfersPage> CursorAt(const uint64_t from) {
    if (doubt) {
      return Fault(CheckFault::kInDoubt, *doubt);
    }
    if (!tip || run.empty()) {
      return Fault(CheckFault::kUnreachable, "no ledger node has shown a tip that verifies");
    }
    const uint64_t up_to = final_height ? *final_height + 1 : 0;
    if (from > up_to) {
      return Error("block " + std::to_string(from) + " is above the final block's next");
    }
    ChainTransfersPage page{.network_id = options.network_id,
                            .genesis_hash = options.genesis_hash,
                            .finalized_height = final_height,
                            .rewound = false,
                            .transfers = {},
                            .next_height = from,
                            .last_hash = ""};
    if (from > 0) {
      const Held* below = At(from - 1);
      if (!below) {
        return Fault(CheckFault::kCatchingUp, "block " + std::to_string(from - 1) + " is not held");
      }
      page.last_hash = below->hash;
    }
    return page;
  }

  Roe<ChainTransfersPage> TransfersTo(const uint64_t account, const uint64_t from, const std::string& after,
                                      const bool through_tip) {
    if (doubt) {
      return Fault(CheckFault::kInDoubt, *doubt);
    }
    if (!tip || run.empty()) {
      return Fault(CheckFault::kUnreachable, "no ledger node has shown a tip that verifies");
    }
    if (through_tip && heartbeat_s == 0) {
      return Error(
          "the network seals no block while idle (heartbeat 0), so a stale tip cannot be told from a quiet "
          "one: nobody is admitted before a payment is final");
    }
    if (through_tip && static_cast<int64_t>(heartbeat_s) > kAdmissionMarginS) {
      return Error("the network's heartbeat (" + std::to_string(heartbeat_s) +
                   " s) is longer than admission's hour: nobody is admitted before a payment is final");
    }
    // Kept from trimming while this reader's cursor is below the final block (see Join).
    asked[account][from > 0 ? from - 1 : 0] = Now();
    if (walk && !walk->accounts.contains(account) && !scanned_from.contains(account)) {
      return Fault(CheckFault::kCatchingUp, "reading the blocks under a new tip first");
    }
    ChainTransfersPage page{.network_id = options.network_id,
                            .genesis_hash = options.genesis_hash,
                            .finalized_height = final_height,
                            .rewound = false,
                            .transfers = {},
                            .next_height = from,
                            .last_hash = after};
    if (from > run.back().height + 1) {
      return Fault(CheckFault::kUnreachable,
                   "block " + std::to_string(from - 1) + " is above the newest tip this relay verified");
    }
    const uint64_t lowest = from > 0 ? from - 1 : 0;
    if (lowest < run.front().height) {
      // The held blocks first, so the account's scan is contiguous down to the front and the extension carries it on:
      // no block is fetched twice for an account asked for the first time.
      auto held_scanned = ScanAccount(account, from);
      if (!held_scanned) {
        return held_scanned.error();
      }
      if (!held_scanned.value()) {
        return Fault(CheckFault::kCatchingUp,
                     "reading account " + std::to_string(account) + "'s transfers in the blocks held");
      }
      auto extended = ExtendDown(lowest, account);
      if (!extended) {
        return extended.error();
      }
      if (!extended.value()) {
        return Fault(CheckFault::kCatchingUp, "reading the blocks below " + std::to_string(run.front().height) +
                                                  " down to " + std::to_string(lowest));
      }
    }
    auto scanned = ScanAccount(account, from);
    if (!scanned) {
      return scanned.error();
    }
    if (!scanned.value()) {
      return Fault(CheckFault::kCatchingUp,
                   "reading account " + std::to_string(account) + "'s transfers in the blocks held");
    }
    if (from > 0) {
      const Held& below = *At(from - 1);
      if (!after.empty() && below.hash != after) {
        page.rewound = true;
        return page;
      }
      page.last_hash = below.hash;
    }
    const std::optional<uint64_t> end_at = through_tip ? std::optional<uint64_t>(run.back().height) : final_height;
    if (!end_at || *end_at < from) {
      return page;
    }
    const uint64_t end = std::min(*end_at, from + kPageBlocks - 1);
    for (uint64_t h = from; h <= end; ++h) {
      const Held& held = *At(h);
      if (auto it = held.to.find(account); it != held.to.end()) {
        for (ChainTransfer t : it->second) {
          if (!through_tip) {
            t.final_at = 0;
          }
          page.transfers.push_back(std::move(t));
        }
      }
    }
    page.next_height = end + 1;
    page.last_hash = At(end)->hash;
    return page;
  }
};

CheckedLedger::CheckedLedger(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

CheckedLedger::~CheckedLedger() {
  Close();
}

std::unique_ptr<CheckedLedger> CheckedLedger::OpenOn(std::vector<std::unique_ptr<LedgerSource>> nodes,
                                                     Options options) {
  auto impl = std::make_unique<Impl>();
  impl->options = std::move(options);
  impl->nodes = std::move(nodes);
  if (!impl->options.kept.empty()) {
    auto kept = ::pp::ledger::utl::binaryUnpack<Kept>(impl->options.kept);
    const auto claimed =
        kept && kept.value().version == Kept::kVersion ? Claimed(kept.value().certificate) : std::nullopt;
    if (claimed && claimed->generation > 1) {
      impl->loaded = std::move(kept.value().certificate);
      impl->loaded_claimed = *claimed;
      impl->saved = impl->options.kept;
      if (!kept.value().generation_tip.empty()) {
        LClient::SignedTip tip;
        if (tip.ltsFromString(kept.value().generation_tip)) {
          impl->loaded_tip = std::move(tip);
        } else {
          Log().warning << "ledger " << impl->options.network_id
                        << ": the generation tip kept from before the start can't be read; dropped";
        }
      }
    } else {
      Log().warning << "ledger " << impl->options.network_id
                    << ": what was kept from before the start is not a beacon certificate this reader kept; dropped";
    }
  }
  return std::unique_ptr<CheckedLedger>(new CheckedLedger(std::move(impl)));
}

CheckedLedger::Options CheckedLedger::KeepingAt(const std::string& path, Options options) {
  std::error_code ec;
  if (const auto size = std::filesystem::file_size(path, ec); !ec && size > kKeptMaxBytes) {
    Log().warning << "ledger " << options.network_id << ": " << path << " is " << size << " bytes, more than "
                  << kKeptMaxBytes << " a kept certificate takes; not read";
  } else if (std::filesystem::exists(path, ec)) {
    std::ifstream in(path, std::ios::binary);
    std::string kept((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) {
      Log().warning << "ledger " << options.network_id << ": cannot read " << path
                    << "; no certificate kept from before";
    } else {
      options.kept = std::move(kept);
    }
  }
  options.keep = [path, network = options.network_id](const std::string& packed) {
    if (auto ok = ::pp::AtomicFileWrite::Write(path, packed); !ok) {
      Log().warning << "ledger " << network << ": cannot keep the beacon certificate in " << path << ": "
                    << ok.error().message;
    }
  };
  return options;
}

Roe<CheckedLedger::CertificateClaim> CheckedLedger::ClaimOf(const std::string& record) {
  auto unpacked = ::pp::ledger::utl::binaryUnpack<LLedger::Record>(record);
  const auto claimed = unpacked ? Claimed(unpacked.value()) : std::nullopt;
  if (!claimed) {
    return Error("not a beacon certificate record");
  }
  if (claimed->generation < 2) {
    return Error("a certificate of generation " + std::to_string(claimed->generation) +
                 ": block 0 carries the first, nothing to keep");
  }
  return CertificateClaim{
      .network_id = claimed->networkId,
      .generation = claimed->generation,
      .cutover_height = claimed->hasCutover() ? std::optional<uint64_t>(claimed->cutoverHeight) : std::nullopt};
}

std::optional<CheckedLedger::KeptClaim> CheckedLedger::ClaimOfKept(const std::string& kept) {
  auto unpacked = ::pp::ledger::utl::binaryUnpack<Kept>(kept);
  if (!unpacked || unpacked.value().version != Kept::kVersion) {
    return std::nullopt;
  }
  auto claim = ClaimOf(::pp::ledger::utl::binaryPack(unpacked.value().certificate));
  if (!claim) {
    return std::nullopt;
  }
  return KeptClaim{.certificate = std::move(claim.value()), .generation_tip = !unpacked.value().generation_tip.empty()};
}

Roe<std::string> CheckedLedger::KeptWith(const std::string& kept, const std::string& record) {
  if (auto claim = ClaimOf(record); !claim) {
    return claim.error();
  }
  auto offered_record = ::pp::ledger::utl::binaryUnpack<LLedger::Record>(record);
  const Certificate offered = *Claimed(offered_record.value());
  auto held = kept.empty() ? Roe<Kept>(Error("none")) : ::pp::ledger::utl::binaryUnpack<Kept>(kept);
  const auto held_claim =
      held && held.value().version == Kept::kVersion ? Claimed(held.value().certificate) : std::nullopt;
  if (held_claim && held_claim->networkId == offered.networkId) {
    if (held_claim->ltsToString() == offered.ltsToString()) {
      return kept; // the same certificate: its tip stays
    }
    if (offered.generation <= held_claim->generation && !AuthorityTrail::replaces(*held_claim, offered)) {
      return Error("the certificate kept is generation " + std::to_string(held_claim->generation) +
                   (held_claim->hasCutover() ? ", a takeover's" : ", a rotation's") +
                   ": one that doesn't supersede it is not written over it");
    }
  }
  Kept out;
  out.certificate = std::move(offered_record.value());
  return ::pp::ledger::utl::binaryPack(out);
}

Roe<std::unique_ptr<CheckedLedger>> CheckedLedger::Open(mesh::MeshHost& mesh, const NetworkCardInfo& card) {
  return Open(mesh, card, Options{});
}

Roe<std::unique_ptr<CheckedLedger>> CheckedLedger::Open(mesh::MeshHost& mesh, const NetworkCardInfo& card,
                                                        Options options) {
  if (card.nodes.empty()) {
    return Error("no ledger node to read");
  }
  auto guest = mesh.AmpGuest();
  if (!guest) {
    return Error("the mesh is not started");
  }
  auto runtime = std::make_shared<::pp::ledger::network::HostedAmpRuntime>(
      ::pp::ledger::network::HostedAmpRuntime::Host{*guest, [&mesh]() { return mesh.AmpListenMultiaddr(); }});
  std::vector<std::unique_ptr<LedgerSource>> nodes;
  for (const auto& address : card.nodes) {
    nodes.push_back(ClientSource(address, [runtime, address]() -> Roe<std::unique_ptr<LClient>> {
      auto client = std::make_unique<LClient>();
      client->attachAmpTransport(*runtime, "node");
      client->setRequestTimeout(kRequestTimeout);
      if (auto dial = client->setAmpPeer("node", address); !dial) {
        return Error(dial.error().message);
      }
      return client;
    }));
  }
  options.network_id = card.network_id;
  options.genesis_hash = card.genesis_hash;
  auto ledger = OpenOn(std::move(nodes), std::move(options));
  ledger->impl_->on_close = [runtime] { runtime->closeHosted(); };
  return ledger;
}

void CheckedLedger::Close() {
  impl_->stopping = true; // a read under way stops at its next block, so the lock comes soon
  const std::lock_guard<std::timed_mutex> lock(impl_->mu);
  if (impl_->closed) {
    return;
  }
  impl_->closed = true;
  impl_->nodes.clear();
  if (impl_->on_close) {
    impl_->on_close();
  }
}

Roe<CheckedStatus> CheckedLedger::Follow() {
  const std::lock_guard<std::timed_mutex> lock(impl_->mu);
  if (impl_->closed) {
    return Fault(CheckFault::kUnreachable, "the ledger reader is closed");
  }
  impl_->call_time = impl_->options.time_per_call;
  return impl_->Follow();
}

Roe<CheckedStatus> CheckedLedger::Glance() {
  std::unique_lock<std::timed_mutex> lock(impl_->mu, std::defer_lock);
  if (!lock.try_lock_for(impl_->options.glance_time)) {
    return Fault(CheckFault::kCatchingUp, "a read of the ledger is under way");
  }
  if (impl_->closed) {
    return Fault(CheckFault::kUnreachable, "the ledger reader is closed");
  }
  impl_->call_time = impl_->options.glance_time;
  return impl_->Follow();
}

std::optional<CheckedStatus> CheckedLedger::LastStatus() const {
  // Not under `mu`: a long read must not hold up the status a metrics scrape asks for.
  const std::lock_guard<std::mutex> lock(impl_->status_mu);
  if (!impl_->snapshot) {
    return std::nullopt;
  }
  CheckedStatus status = impl_->snapshot->status;
  status.tip_age_s = impl_->Now() - impl_->snapshot->slot_start;
  return status;
}

Roe<bool> CheckedLedger::AccountExists(const uint64_t account) {
  std::unique_lock<std::timed_mutex> lock(impl_->mu, std::defer_lock);
  if (!lock.try_lock_for(impl_->options.glance_time)) {
    return Fault(CheckFault::kCatchingUp, "a read of the ledger is under way");
  }
  if (impl_->closed) {
    return Fault(CheckFault::kUnreachable, "the ledger reader is closed");
  }
  impl_->call_time = impl_->options.glance_time;
  return impl_->AccountExists(account);
}

Roe<ChainTransfersPage> CheckedLedger::TransfersTo(const uint64_t account, const uint64_t from,
                                                   const std::string& after, const bool through_tip) {
  const std::lock_guard<std::timed_mutex> lock(impl_->mu);
  if (impl_->closed) {
    return Fault(CheckFault::kUnreachable, "the ledger reader is closed");
  }
  impl_->call_time = impl_->options.time_per_call;
  return impl_->TransfersTo(account, from, after, through_tip);
}

Roe<ChainTransfersPage> CheckedLedger::CursorAt(const uint64_t from) {
  std::unique_lock<std::timed_mutex> lock(impl_->mu, std::defer_lock);
  if (!lock.try_lock_for(impl_->options.glance_time)) {
    return Fault(CheckFault::kCatchingUp, "a read of the ledger is under way");
  }
  if (impl_->closed) {
    return Fault(CheckFault::kUnreachable, "the ledger reader is closed");
  }
  return impl_->CursorAt(from);
}

namespace {

class ClientLedgerSource : public LedgerSource {
public:
  ClientLedgerSource(std::string name, std::function<Roe<std::unique_ptr<LClient>>()> make)
      : name_(std::move(name)), make_(std::move(make)) {}

  const std::string& Name() const override { return name_; }

  Roe<LClient::BeaconState> BeaconState() override {
    return Call<LClient::BeaconState>([](LClient& c) { return c.fetchBeaconState(); });
  }
  Roe<LLedger::ChainNode> Block(const uint64_t id) override {
    return Call<LLedger::ChainNode>([id](LClient& c) { return c.fetchBlock(id); });
  }
  Roe<LClient::AuthorityProof> AuthorityProof(const uint64_t up_to_block) override {
    return Call<LClient::AuthorityProof>([up_to_block](LClient& c) { return c.fetchAuthorityProof(up_to_block); });
  }
  Roe<LClient::AccountProof> AccountProof(const uint64_t account) override {
    return Call<LClient::AccountProof>([account](LClient& c) { return c.fetchAccountProof(account); });
  }

private:
  template <typename T, typename F>
  Roe<T> Call(F f) {
    if (!client_) {
      auto made = make_();
      if (!made) {
        return made.error();
      }
      client_ = std::move(made.value());
    }
    auto reply = f(*client_);
    if (!reply) {
      return Error(reply.error().message);
    }
    return std::move(reply.value());
  }

  std::string name_;
  std::function<Roe<std::unique_ptr<LClient>>()> make_;
  std::unique_ptr<LClient> client_;
};

} // namespace

std::unique_ptr<LedgerSource> ClientSource(std::string name, std::function<Roe<std::unique_ptr<LClient>>()> make) {
  return std::make_unique<ClientLedgerSource>(std::move(name), std::move(make));
}

} // namespace pp::node::ledger
