#pragma once

// The relay's payment ledgers on a node built with both the relay and the ledger capability (projects/relay-payment
// RP003): the relay reads through its PaymentLedger, the ledger capability reads pp-ledger's networks, and this joins
// them. Header-only: main.cpp includes it when both services are built (PP_NODE_HAS_RELAY, PP_NODE_HAS_LEDGER).

#include "node/ledger/LedgerReader.h"
#include "node/relay/PaymentLedger.h"
#include "node/relay/RelaySettings.h"

#include "common/Logger.h"
#include "mesh/host/MeshHost.h"

#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace pp::node::app {
using namespace ::pp::core;

/** One network, as its card names it, read through the ledger capability's ChainReader (opened on first read). */
class CardPaymentLedger : public relay::PaymentLedger {
public:
  CardPaymentLedger(mesh::MeshHost& mesh, ledger::NetworkCardInfo card) : mesh_(mesh), card_(std::move(card)) {}

  const std::string& NetworkId() const override { return card_.network_id; }
  const std::string& GenesisHash() const override { return card_.genesis_hash; }

  Roe<relay::LedgerStatus> Status() override {
    auto reader = Reader();
    if (!reader) {
      return reader.error();
    }
    auto status = (*reader)->Status();
    if (!status) {
      return status.error();
    }
    return relay::LedgerStatus{
        .network_id = status->network_id, .finalized_height = status->finalized_height, .doubt = status->doubt};
  }

  Roe<relay::LedgerTransfersPage> TransfersTo(const uint64_t account, const uint64_t from,
                                              const std::string& after) override {
    return Read(account, from, after, false);
  }

  Roe<relay::LedgerTransfersPage> TailTo(const uint64_t account, const uint64_t from,
                                         const std::string& after) override {
    return Read(account, from, after, true);
  }

  Roe<bool> AccountExists(const uint64_t account) override {
    auto reader = Reader();
    if (!reader) {
      return reader.error();
    }
    return (*reader)->AccountExists(account);
  }

  void Close() {
    const std::lock_guard<std::mutex> lock(mu_);
    closed_ = true;
    if (reader_) {
      reader_->Close();
    }
  }

private:
  Roe<relay::LedgerTransfersPage> Read(const uint64_t account, const uint64_t from, const std::string& after,
                                       const bool through_tip) {
    auto reader = Reader();
    if (!reader) {
      return reader.error();
    }
    auto page = (*reader)->TransfersTo(account, from, after, through_tip);
    if (!page) {
      return page.error();
    }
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

  Roe<ledger::ChainReader*> Reader() {
    const std::lock_guard<std::mutex> lock(mu_);
    if (closed_) {
      return Error("the node is stopping");
    }
    if (!reader_) {
      auto opened = ledger::ChainReader::Open(mesh_, card_.nodes);
      if (!opened) {
        return opened.error();
      }
      reader_ = std::move(*opened);
    }
    return reader_.get();
  }

  mesh::MeshHost& mesh_;
  const ledger::NetworkCardInfo card_;
  std::mutex mu_;
  bool closed_ = false;
  std::unique_ptr<ledger::ChainReader> reader_;
};

/**
 * The ledger networks the relay can take payment on: the settings' (a network id, a node and its genesis) and the
 * cards in its networks folder, read once at start (a new card needs a restart). Close before the mesh stops.
 */
class NodePaymentLedgers {
public:
  NodePaymentLedgers(mesh::MeshHost& mesh, const relay::RelaySettings& settings, const std::string& folder) {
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
      ledgers_.emplace(network, std::make_shared<CardPaymentLedger>(mesh, std::move(card)));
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
  std::map<std::string, std::shared_ptr<CardPaymentLedger>> ledgers_; // fixed after construction: read without a lock
};

} // namespace pp::node::app
