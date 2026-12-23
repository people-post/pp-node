#pragma once

// A ledger for the relay's payment tests: it answers as pp-ledger's transfers read does, over blocks a test adds.

#include "node/relay/PaymentLedger.h"

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "node/Names.h"

namespace pp::node::relay::testing {
using namespace ::pp::core;

inline constexpr uint64_t kPayTo = 4242;
inline const std::string kNetwork = "pp-test-net";

inline std::string Hash(const char c) {
  return std::string(32, c);
}

/** A ledger that answers as pp-ledger's transfers read does, over blocks the test adds. */
class FakeLedger : public PaymentLedger {
public:
  struct Block {
    std::string hash;
    std::vector<std::pair<uint64_t, LedgerTransfer>> to; // (account, transfer)
    /** Unix seconds from which it is final (its header's `finalAt`). */
    int64_t final_at_s = 0;
  };

  FakeLedger() { blocks.push_back(Block{.hash = genesis, .to = {}}); }

  const std::string& NetworkId() const override { return card_network; }
  const std::string& GenesisHash() const override { return card_genesis; }

  Roe<LedgerStatus> Status() override {
    ++reads;
    if (fail) {
      return Error("connection refused");
    }
    if (doubt) {
      return Error(static_cast<int32_t>(LedgerFault::kInDoubt), *doubt);
    }
    if (fault) {
      return Error(static_cast<int32_t>(*fault), "fault " + std::to_string(static_cast<int>(*fault)));
    }
    return LedgerStatus{.network_id = network, .finalized_height = finalized, .tip_age_s = 0, .behind_total = 0};
  }

  Roe<LedgerStatus> Glance() override {
    ++glances;
    return Status();
  }

  Roe<LedgerTransfersPage> TransfersTo(const uint64_t account, const uint64_t from, const std::string& after) override {
    ++reads;
    ++pages;
    if (fail) {
      return Error("connection refused");
    }
    LedgerTransfersPage page{.network_id = network, .genesis_hash = genesis, .finalized_height = finalized};
    page.next_height = from;
    if (from > 0) {
      if (from - 1 >= blocks.size()) {
        return Error("block not held");
      }
      if (!after.empty() && after != blocks[from - 1].hash) {
        page.rewound = true;
        return page;
      }
      page.last_hash = blocks[from - 1].hash;
    }
    if (!finalized || from > *finalized) {
      return page;
    }
    const uint64_t end = std::min<uint64_t>(*finalized + 1, from + page_blocks);
    for (uint64_t h = from; h < end; ++h) {
      for (const auto& [to, t] : blocks[h].to) {
        if (to == account) {
          page.transfers.push_back(t);
        }
      }
    }
    page.next_height = end;
    page.last_hash = blocks[end - 1].hash;
    return page;
  }

  /** A cursor's start from the blocks held, no transfers read (as the checked reader answers). */
  Roe<LedgerTransfersPage> CursorAt(const uint64_t account, const uint64_t from) override {
    (void)account;
    ++reads;
    if (fail) {
      return Error("connection refused");
    }
    if (fault) {
      return Error(static_cast<int32_t>(*fault), "fault " + std::to_string(static_cast<int>(*fault)));
    }
    if (from > 0 && from - 1 >= blocks.size()) {
      return Error("block not held");
    }
    return LedgerTransfersPage{.network_id = network,
                               .genesis_hash = genesis,
                               .finalized_height = finalized,
                               .next_height = from,
                               .last_hash = from > 0 ? blocks[from - 1].hash : ""};
  }

  /** pp-ledger's version 2 read: up to the tip, each transfer with its block's finality time. */
  Roe<LedgerTransfersPage> TailTo(const uint64_t account, const uint64_t from, const std::string& after) override {
    ++reads;
    if (fail) {
      return Error("connection refused");
    }
    if (!reads_tail) {
      return Error("the network's heartbeat is longer than admission's hour");
    }
    LedgerTransfersPage page{.network_id = network, .genesis_hash = genesis, .finalized_height = finalized};
    page.next_height = from;
    if (from > 0) {
      if (from - 1 >= blocks.size()) {
        page.rewound = true; // its block from - 1 was dropped
        return page;
      }
      if (!after.empty() && after != blocks[from - 1].hash) {
        page.rewound = true;
        return page;
      }
      page.last_hash = blocks[from - 1].hash;
    }
    if (from >= blocks.size()) {
      return page;
    }
    const uint64_t end = std::min<uint64_t>(blocks.size(), from + page_blocks);
    for (uint64_t h = from; h < end; ++h) {
      for (auto [to, t] : blocks[h].to) {
        if (to == account) {
          t.final_at_s = blocks[h].final_at_s;
          page.transfers.push_back(t);
        }
      }
    }
    page.next_height = end;
    page.last_hash = blocks[end - 1].hash;
    return page;
  }

  Roe<bool> AccountExists(const uint64_t account) override {
    ++reads;
    if (fail) {
      return Error("connection refused");
    }
    return account != missing_account;
  }

  /** Adds a block holding `transfers` to `account` (indexes in order); returns its height. */
  uint64_t AddBlock(const std::vector<LedgerTransfer>& transfers = {}, const uint64_t account = kPayTo) {
    const uint64_t height = blocks.size();
    Block b{.hash = Hash(static_cast<char>('a' + height % 26)) + std::to_string(height), .to = {}};
    uint64_t index = 0;
    for (auto t : transfers) {
      t.height = height;
      t.index = index++;
      b.to.emplace_back(account, t);
    }
    blocks.push_back(std::move(b));
    return height;
  }
  void FinalizeAll() { finalized = blocks.size() - 1; }
  /** Adds a block that is final from `final_at_s` (Unix seconds); returns its height. */
  uint64_t AddBlockFinalAt(const std::vector<LedgerTransfer>& transfers, const int64_t final_at_s) {
    const uint64_t height = AddBlock(transfers);
    blocks[height].final_at_s = final_at_s;
    return height;
  }
  /** The ledger drops its blocks from `height` on (none of them final). */
  void DropFrom(const uint64_t height) { blocks.resize(height); }

  std::string card_network = kNetwork;
  std::string card_genesis = Hash('G');
  std::string network = kNetwork;
  std::string genesis = Hash('G');
  std::optional<uint64_t> finalized = 0;
  /** Evidence the checked reader holds that the history is in doubt: its status fails with kInDoubt. */
  std::optional<std::string> doubt;
  /** Another fault its status fails with (kStale, kCatchingUp, ...). */
  std::optional<LedgerFault> fault;
  bool fail = false;
  /** False: a ledger that can't read ahead of finality (a heartbeat over admission's hour). */
  bool reads_tail = true;
  uint64_t missing_account = 0;
  uint64_t page_blocks = 1000;
  int reads = 0;
  int glances = 0;
  int pages = 0; // TransfersTo calls
  std::vector<Block> blocks;
};

inline LedgerTransfer Pay(const std::string& reference, const uint64_t amount) {
  return LedgerTransfer{.is_transfer = true, .token_id = 0, .amount = amount, .meta = reference};
}

} // namespace pp::node::relay::testing
