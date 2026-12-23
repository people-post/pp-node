#pragma once

// The relay's payment ledgers on a node built with both the relay and the ledger capability (projects/relay-payment
// RP003): the relay reads through its PaymentLedger, the ledger capability reads pp-ledger's networks, and this joins
// them. Header-only: main.cpp includes it when both services are built (PP_NODE_HAS_RELAY, PP_NODE_HAS_LEDGER).

#include "node/ledger/CheckedLedger.h"
#include "node/ledger/LedgerReader.h"
#include "node/relay/PaymentLedger.h"
#include "node/relay/RelaySettings.h"

#include "common/AtomicFileWrite.h"
#include "common/LogText.h"
#include "common/Logger.h"
#include "core/people/card/SharedFile.h"
#include "mesh/host/MeshHost.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <ostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pp::node::app {
using namespace ::pp::core;

/**
 * The networks a relay reads payments on: the cards in `folder`, and the settings' network over a card of the same id.
 * Each problem with a card goes in `problems`.
 */
inline std::map<std::string, ledger::NetworkCardInfo> PaymentNetworkCards(const relay::RelaySettings& settings,
                                                                          const std::string& folder,
                                                                          std::vector<std::string>* problems) {
  auto cards = ledger::ReadNetworkCards(folder, problems);
  if (!settings.payment_network.empty()) {
    // Settings win over a card for the same network (RelaySettings checked the genesis is 64 hex digits).
    cards[settings.payment_network] =
        ledger::NetworkCardInfo{.network_id = settings.payment_network,
                                .genesis_hash = ledger::GenesisFromHex(settings.payment_genesis).value_or(""),
                                .nodes = {settings.payment_ledger}};
  }
  return cards;
}

/** The folder a relay reads its network cards from: its settings' `payment_networks`, else the profile's `networks`. */
inline std::string PaymentNetworksFolder(const relay::RelaySettings& settings, const std::string& profile_data_dir) {
  return settings.payment_networks.empty() ? profile_data_dir + "/networks" : settings.payment_networks;
}

/**
 * Where a relay keeps a network's highest beacon certificate and the lowest tip of its generation
 * (CheckedLedger::KeepingAt): one file a network in `<relay dir>/ledger-certificates/`, named by the network id in hex.
 */
inline std::string KeptLedgerFile(const std::string& relay_dir, const std::string& network) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string hex;
  for (const unsigned char c : network) {
    hex.push_back(kDigits[c >> 4]);
    hex.push_back(kDigits[c & 0x0f]);
  }
  return relay_dir + "/ledger-certificates/" + hex + ".kept"; // hex only: the id names no other path
}

/** `pp-node operator ledger-certificate`'s usage lines. */
inline std::string LedgerCertificateUsage() {
  return "  ledger-certificate <file>    hand the relay's ledger reader a beacon certificate it may not have met (a\n"
         "                               .ppcert, as pp-client beacon-cert-file writes it, or the packed record):\n"
         "                               kept for its network as the reader keeps the highest one, checked at the\n"
         "                               next start before it bounds anything; never over a later one\n";
}

/** `file`'s bytes, up to `max_bytes`; else why not. */
inline Roe<std::string> ReadSmallFile(const std::string& file, const size_t max_bytes) {
  std::error_code ec;
  const auto size = std::filesystem::file_size(file, ec);
  if (ec) {
    return Error("cannot read " + file + ": " + ec.message());
  }
  if (size > max_bytes) {
    return Error(file + " is " + std::to_string(size) + " bytes, more than " + std::to_string(max_bytes));
  }
  std::ifstream in(file, std::ios::binary);
  if (!in.is_open()) {
    return Error("cannot open " + file);
  }
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (in.bad()) {
    return Error("cannot read " + file);
  }
  return text;
}

/**
 * `ledger-certificate <file>` (projects/relay-payment RP012): a beacon certificate an operator hands to the relay's
 * reader, as pp-ledger's operators publish each one beside the network card, kept in the network's file as a read
 * that held it would keep it (CheckedLedger::KeptWith). Only for a network in `networks` (PaymentNetworkCards'): one
 * the relay reads. Input, never trusted: the next read checks it. Run with the node stopped (the data folder's lock):
 * a running relay writes the file from what it holds.
 */
inline int RunLedgerCertificateCommand(const std::vector<std::string>& args, const std::string& relay_dir,
                                       const std::map<std::string, ledger::NetworkCardInfo>& networks,
                                       std::ostream& out, std::ostream& err) {
  if (args.size() != 1) {
    err << "usage: pp-node operator ledger-certificate <file>\n";
    return 2;
  }
  // Whatever the file says reaches the terminal as one clean line: it is outside text.
  const auto said = [](const std::string& text) { return logging::LogOutsideText(text); };
  const auto describe = [&](const ledger::CheckedLedger::CertificateClaim& c) {
    return "generation " + std::to_string(c.generation) + "'s certificate (" +
           (c.cutover_height ? "a takeover's, cutover at block " + std::to_string(*c.cutover_height)
                             : std::string("a rotation's, no cutover")) +
           ")";
  };
  constexpr size_t kMaxFileBytes = 4 * ledger::CheckedLedger::kKeptMaxBytes;
  auto text = ReadSmallFile(args[0], kMaxFileBytes);
  if (!text) {
    err << text.error().message << "\n";
    return 1;
  }
  std::string record = *text;
  auto envelope = ReadSharedFile(*text, kMaxFileBytes);
  if (envelope && envelope->format == kCertificateFileFormat) {
    auto file = ReadCertificateFile(*text);
    if (!file) {
      err << args[0] << ": " << said(file.error().message) << "\n";
      return 1;
    }
    if (file->kind != kCertificateKindBeacon) {
      err << args[0] << " is a " << said(file->kind) << ", not a beacon certificate\n";
      return 1;
    }
    record.assign(file->certificate.begin(), file->certificate.end());
  }
  auto claim = ledger::CheckedLedger::ClaimOf(record);
  if (!claim) {
    err << args[0] << ": " << said(claim.error().message) << "\n";
    return 1;
  }
  const std::string network = said(claim->network_id);
  if (!networks.contains(claim->network_id)) {
    err << args[0] << " is a certificate for network " << network << ", which this relay reads no card for; not kept\n";
    return 1;
  }
  const std::string path = KeptLedgerFile(relay_dir, claim->network_id);
  std::string kept;
  std::error_code ec;
  if (std::filesystem::exists(path, ec)) {
    auto held = ReadSmallFile(path, ledger::CheckedLedger::kKeptMaxBytes);
    if (held) {
      kept = std::move(*held);
    } else {
      out << held.error().message << ": replaced, as the relay would drop it\n";
    }
  }
  auto with = ledger::CheckedLedger::KeptWith(kept, record);
  if (!with) {
    err << "not kept for network " << network << ": " << with.error().message << " (" << path << ")\n";
    return 1;
  }
  const std::string what = describe(*claim) + " for network " + network;
  if (*with == kept) {
    out << what << " is the one kept already; nothing changed (" << path << ")\n";
    return 0;
  }
  std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
  // What it replaces, kept beside it (one copy): the new one is a claim no read has checked yet.
  const std::string aside = path + ".replaced";
  if (!kept.empty()) {
    if (auto copied = ::pp::AtomicFileWrite::Write(aside, kept); !copied) {
      err << "cannot keep the replaced file in " << aside << ": " << copied.error().message << "; nothing changed\n";
      return 1;
    }
  }
  if (auto written = ::pp::AtomicFileWrite::Write(path, *with); !written) {
    err << "cannot write " << path << ": " << written.error().message << "\n";
    return 1;
  }
  out << "kept " << what << " in " << path << ".\n";
  if (!kept.empty()) {
    const auto replaced = ledger::CheckedLedger::ClaimOfKept(kept);
    out << "It replaces "
        << (replaced ? describe(replaced->certificate) +
                           (replaced->generation_tip ? ", and the tip of its generation kept with it, which goes too"
                                                     : std::string())
                     : std::string("a file the relay could not read"))
        << "; that file is now " << aside << ".\n";
  }
  out << "Nothing trusts it yet: the relay's next read checks it against the chain's admin set, and it bounds nothing "
         "until a read takes it.";
  if (!kept.empty()) {
    out << " If no read takes it (the relay's log says so), put " << aside << " back as " << path << ", or remove "
        << path << ": until then the relay is bounded only as at a fresh start.";
  }
  out << "\n";
  return 0;
}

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
    auto cards = PaymentNetworkCards(settings, folder, &problems);
    for (const auto& problem : problems) {
      log.warning << "relay payments: " << problem;
    }
    for (auto& [network, card] : cards) {
      if (card.nodes.empty()) {
        log.warning << "relay payments: the card for " << network << " names no node to read; not used";
        continue;
      }
      ledgers_.emplace(network,
                       std::make_shared<CardPaymentLedger>(mesh, std::move(card), KeptLedgerFile(relay_dir, network)));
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
