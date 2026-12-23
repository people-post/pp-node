#pragma once

// The relay's payment ledgers on a node built with both the relay and the ledger capability (projects/relay-payment
// RP003): the relay reads through its PaymentLedger, the ledger capability reads pp-ledger's networks, and this joins
// them. Header-only: main.cpp includes it when both services are built (PP_NODE_HAS_RELAY, PP_NODE_HAS_LEDGER).

#include "node/ledger/CheckedLedger.h"
#include "node/ledger/LedgerReader.h"
#include "node/relay/PaymentLedger.h"
#include "node/relay/RelaySettings.h"

#include "common/Logger.h"
#include "mesh/host/MeshHost.h"

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pp::node::app {
using namespace ::pp::core;

/**
 * One network, as its card names it, read through the ledger capability's CheckedLedger (opened on first read): every
 * answer checked by this node (projects/relay-payment RP012).
 */
class CardPaymentLedger : public relay::PaymentLedger {
public:
  /** `kept`: the file that keeps the network's highest beacon certificate across starts; empty: none kept. */
  CardPaymentLedger(mesh::MeshHost& mesh, ledger::NetworkCardInfo card, std::string kept)
      : mesh_(mesh), card_(std::move(card)), kept_(std::move(kept)) {}

  const std::string& NetworkId() const override { return card_.network_id; }
  const std::string& GenesisHash() const override { return card_.genesis_hash; }

  Roe<relay::LedgerStatus> Status() override {
    auto checked = Checked();
    if (!checked) {
      return checked.error();
    }
    auto status = (*checked)->Follow();
    if (!status) {
      return Relayed(status.error());
    }
    return ToRelay(*status);
  }

  Roe<relay::LedgerStatus> Glance() override {
    auto checked = Checked();
    if (!checked) {
      return checked.error();
    }
    auto status = (*checked)->Glance();
    if (!status) {
      return Relayed(status.error());
    }
    return ToRelay(*status);
  }

  std::optional<relay::LedgerStatus> Held() const override {
    const std::lock_guard<std::mutex> lock(mu_);
    if (!checked_) {
      return std::nullopt;
    }
    auto status = checked_->LastStatus();
    return status ? std::optional<relay::LedgerStatus>(ToRelay(*status)) : std::nullopt;
  }

  Roe<relay::LedgerTransfersPage> TransfersTo(const uint64_t account, const uint64_t from,
                                              const std::string& after) override {
    return Read(account, from, after, false);
  }

  Roe<relay::LedgerTransfersPage> TailTo(const uint64_t account, const uint64_t from,
                                         const std::string& after) override {
    return Read(account, from, after, true);
  }

  Roe<relay::LedgerTransfersPage> CursorAt(const uint64_t account, const uint64_t from) override {
    (void)account; // a cursor's start is the same for every account
    auto checked = Checked();
    if (!checked) {
      return checked.error();
    }
    auto page = (*checked)->CursorAt(from);
    if (!page) {
      return Relayed(page.error());
    }
    return ToRelay(*page);
  }

  Roe<bool> AccountExists(const uint64_t account) override {
    auto checked = Checked();
    if (!checked) {
      return checked.error();
    }
    auto exists = (*checked)->AccountExists(account);
    if (!exists) {
      return Relayed(exists.error());
    }
    return *exists;
  }

  void Close() {
    const std::lock_guard<std::mutex> lock(mu_);
    closed_ = true;
    if (checked_) {
      checked_->Close();
    }
  }

private:
  relay::LedgerStatus ToRelay(const ledger::CheckedStatus& status) const {
    return relay::LedgerStatus{.network_id = card_.network_id,
                               .finalized_height = status.final_height,
                               .tip_age_s = status.tip_age_s,
                               .behind_total = status.behind_total,
                               .final_refused_total = status.final_refused_total};
  }

  /** The ledger capability's fault as the relay's (the same meanings, named on each side). */
  static Error Relayed(const Error& error) {
    const auto fault = ledger::FaultOf(error);
    if (!fault) {
      return error;
    }
    relay::LedgerFault out = relay::LedgerFault::kUnreachable;
    switch (*fault) {
      case ledger::CheckFault::kUnreachable:
        out = relay::LedgerFault::kUnreachable;
        break;
      case ledger::CheckFault::kWrongNetwork:
        out = relay::LedgerFault::kWrongNetwork;
        break;
      case ledger::CheckFault::kInDoubt:
        out = relay::LedgerFault::kInDoubt;
        break;
      case ledger::CheckFault::kStale:
        out = relay::LedgerFault::kStale;
        break;
      case ledger::CheckFault::kCatchingUp:
        out = relay::LedgerFault::kCatchingUp;
        break;
    }
    return Error(static_cast<int32_t>(out), error.message);
  }

  Roe<relay::LedgerTransfersPage> Read(const uint64_t account, const uint64_t from, const std::string& after,
                                       const bool through_tip) {
    auto checked = Checked();
    if (!checked) {
      return checked.error();
    }
    auto page = (*checked)->TransfersTo(account, from, after, through_tip);
    if (!page) {
      return Relayed(page.error());
    }
    return ToRelay(*page);
  }

  static relay::LedgerTransfersPage ToRelay(const ledger::ChainTransfersPage& page_in) {
    const ledger::ChainTransfersPage* page = &page_in;
    relay::LedgerTransfersPage out{.network_id = page->network_id,
                                   .genesis_hash = page->genesis_hash,
                                   .finalized_height = page->finalized_height,
                                   .rewound = page->rewound,
                                   .transfers = {},
                                   .next_height = page->next_height,
                                   .last_hash = page->last_hash};
    for (const auto& t : page->transfers) {
      out.transfers.push_back(relay::LedgerTransfer{.height = t.height,
                                                    .index = t.index,
                                                    .is_transfer = t.is_transfer,
                                                    .token_id = t.token_id,
                                                    .amount = t.amount,
                                                    .meta = t.meta,
                                                    .final_at_s = t.final_at});
    }
    return out;
  }

  Roe<ledger::CheckedLedger*> Checked() {
    const std::lock_guard<std::mutex> lock(mu_);
    if (closed_) {
      return Error("the node is stopping");
    }
    if (!checked_) {
      ledger::CheckedLedger::Options options{.network_id = card_.network_id};
      auto opened = ledger::CheckedLedger::Open(
          mesh_, card_, kept_.empty() ? options : ledger::CheckedLedger::KeepingAt(kept_, std::move(options)));
      if (!opened) {
        return opened.error();
      }
      checked_ = std::move(*opened);
    }
    return checked_.get();
  }

  mesh::MeshHost& mesh_;
  const ledger::NetworkCardInfo card_;
  const std::string kept_;
  mutable std::mutex mu_;
  bool closed_ = false;
  std::unique_ptr<ledger::CheckedLedger> checked_;
};

/**
 * The ledger networks the relay can take payment on: the settings' (a network id, a node and its genesis) and the
 * cards in its networks folder, read once at start (a new card needs a restart). Close before the mesh stops.
 */
class NodePaymentLedgers {
public:
  /**
   * `relay_dir`: the relay role's folder; each network's highest beacon certificate and the lowest tip of its
   * generation are kept in its `ledger-certificates` folder, one file a network (named by the network id in hex),
   * across starts (RP012).
   */
  NodePaymentLedgers(mesh::MeshHost& mesh, const relay::RelaySettings& settings, const std::string& folder,
                     const std::string& relay_dir) {
    auto log = logging::getLogger("pp-node");
    std::vector<std::string> problems;
    auto cards = ledger::ReadNetworkCards(folder, &problems);
    for (const auto& problem : problems) {
      log.warning << "relay payments: " << problem;
    }
    if (!settings.payment_network.empty()) {
      // Settings win over a card for the same network (RelaySettings checked the genesis is 64 hex digits).
      cards[settings.payment_network] =
          ledger::NetworkCardInfo{.network_id = settings.payment_network,
                                  .genesis_hash = ledger::GenesisFromHex(settings.payment_genesis).value_or(""),
                                  .nodes = {settings.payment_ledger}};
    }
    for (auto& [network, card] : cards) {
      if (card.nodes.empty()) {
        log.warning << "relay payments: the card for " << network << " names no node to read; not used";
        continue;
      }
      const std::string kept = relay_dir + "/ledger-certificates/" + HexOf(network) + ".kept";
      ledgers_.emplace(network, std::make_shared<CardPaymentLedger>(mesh, std::move(card), kept));
    }
    for (const auto& [network, _] : ledgers_) {
      log.info << "relay payments: can read ledger network " << network;
    }
  }

  std::vector<std::string> Networks() const {
    std::vector<std::string> out;
    for (const auto& [network, _] : ledgers_) {
      out.push_back(network);
    }
    return out;
  }

  std::shared_ptr<relay::PaymentLedger> Ledger(const std::string& network) const {
    const auto it = ledgers_.find(network);
    return it == ledgers_.end() ? nullptr : it->second;
  }

  void Close() {
    for (auto& [_, ledger] : ledgers_) {
      ledger->Close();
    }
  }

private:
  static std::string HexOf(const std::string& text) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    for (const unsigned char c : text) {
      out.push_back(kDigits[c >> 4]);
      out.push_back(kDigits[c & 0x0f]);
    }
    return out;
  }

  std::map<std::string, std::shared_ptr<CardPaymentLedger>> ledgers_; // fixed after construction: read without a lock
};

} // namespace pp::node::app
