#include "node/relay/PaymentWatcher.h"

#include "common/Logger.h"
#include "common/Utilities.h"

#include <utility>

namespace pp::node::relay {
using namespace ::pp::core;
namespace {

auto Log() {
  return logging::getLogger("pp-node");
}

// A reason the page's chain isn't the network the card names; none when it is.
std::optional<std::string> WrongChain(const PaymentLedger& ledger, const std::string& network_id,
                                      const std::string& genesis_hash) {
  if (network_id != ledger.NetworkId()) {
    return "the ledger node serves network " + network_id + ", not " + ledger.NetworkId();
  }
  if (genesis_hash.empty()) {
    return "the ledger node does not hold block 0 of " + ledger.NetworkId();
  }
  if (genesis_hash != ledger.GenesisHash()) {
    return "the ledger node serves another genesis of " + ledger.NetworkId() + " than its network card's";
  }
  return std::nullopt;
}

} // namespace

PaymentWatcher::PaymentWatcher(std::shared_ptr<PaymentStore> store, Options options)
    : store_(std::move(store)), options_(std::move(options)) {}

PaymentWatcher::~PaymentWatcher() {
  Stop();
}

void PaymentWatcher::Start() {
  periodic_.Start(options_.interval, [this] { ReadOnce(); }, /*now=*/true);
}

void PaymentWatcher::Stop() {
  periodic_.Stop();
}

int64_t PaymentWatcher::Now() const {
  return options_.clock ? options_.clock() : util::NowUnixMs();
}

void PaymentWatcher::ReadOnce() {
  const std::lock_guard<std::mutex> pass(read_mu_);
  const int64_t now = Now();
  if (auto tidy = store_->Tidy(now); !tidy) {
    Log().error << "relay payments: " << tidy.error().message;
  }
  auto targets = store_->OpenTargets(now);
  if (!targets) {
    Log().error << "relay payments: " << targets.error().message;
    return;
  }
  std::map<std::string, std::vector<uint64_t>> by_network;
  for (const auto& t : *targets) {
    by_network[t.network].push_back(t.pay_to);
  }
  {
    // A network with nothing open has nothing to say: its next read starts afresh.
    const std::lock_guard<std::mutex> lock(mu_);
    std::erase_if(networks_, [&](const auto& n) { return !by_network.contains(n.first); });
  }
  for (const auto& [network, pay_tos] : by_network) {
    ReadNetwork(network, pay_tos, now);
  }
}

void PaymentWatcher::ReadNetwork(const std::string& network, const std::vector<uint64_t>& pay_tos, const int64_t now) {
  auto ledger = options_.ledger ? options_.ledger(network) : nullptr;
  if (!ledger) {
    Stopped(network, "no network card or setting for ledger network " + network);
    return;
  }
  auto status = ledger->Status();
  if (!status) {
    Failed(network, "the ledger node does not answer: " + status.error().message);
    return;
  }
  if (status->network_id != ledger->NetworkId()) {
    Stopped(network, "the ledger node serves network " + status->network_id + ", not " + network);
    return;
  }
  if (status->doubt) {
    Stopped(network, "the ledger's history is in doubt: " + *status->doubt);
    return;
  }
  for (const uint64_t pay_to : pay_tos) {
    auto read = ReadTarget(*ledger, PaymentTarget{.network = network, .pay_to = pay_to}, *status, now);
    if (!read) {
      Failed(network, "reading transfers to " + std::to_string(pay_to) + ": " + read.error().message);
      return;
    }
    if (*read) {
      Stopped(network, **read);
      return;
    }
    ReadTail(*ledger, PaymentTarget{.network = network, .pay_to = pay_to});
  }
  Succeeded(network);
}

void PaymentWatcher::ReadTail(PaymentLedger& ledger, const PaymentTarget& target) {
  auto held = store_->Cursor(target);
  if (!held || !*held) {
    store_->ClearSeen(target);
    return;
  }
  PaymentCursor at = **held;
  std::vector<LedgerTransfer> tail;
  for (int i = 0; i < options_.max_pages; ++i) {
    auto page = ledger.TailTo(target.pay_to, at.next_height, at.last_hash);
    if (!page) {
      store_->ClearSeen(target);
      TailUnread(target.network, page.error().message);
      return;
    }
    if (auto wrong = WrongChain(ledger, page->network_id, page->genesis_hash); wrong || page->rewound) {
      // The final read just checked the history; a tail that moves under it is read again next pass.
      store_->ClearSeen(target);
      return;
    }
    tail.insert(tail.end(), page->transfers.begin(), page->transfers.end());
    if (page->next_height == at.next_height) {
      break; // at the tip
    }
    at = PaymentCursor{.next_height = page->next_height, .last_hash = page->last_hash};
  }
  if (auto put = store_->PutSeen(target, tail); !put) {
    Log().error << "relay payments: " << put.error().message;
    return;
  }
  TailRead(target.network);
}

Roe<std::optional<std::string>> PaymentWatcher::ReadTarget(PaymentLedger& ledger, const PaymentTarget& target,
                                                           const LedgerStatus& status, const int64_t now) {
  auto held = store_->Cursor(target);
  if (!held) {
    return held.error();
  }
  if (!*held) {
    // A reference is always kept with its cursor (PutQuote); start one should a store have lost it.
    auto start = StartFrom(ledger, target.pay_to, status);
    if (!start) {
      return start.error();
    }
    Log().warning << "relay payments: no cursor for " << target.network << " account " << target.pay_to
                  << "; reading from block " << start->next_height;
    if (auto put = store_->PutCursor(target, *start); !put) {
      return put.error();
    }
    return std::optional<std::string>();
  }
  PaymentCursor cursor = **held;
  for (int i = 0; i < options_.max_pages; ++i) {
    auto page = ledger.TransfersTo(target.pay_to, cursor.next_height, cursor.last_hash);
    if (!page) {
      return page.error();
    }
    if (auto wrong = WrongChain(ledger, page->network_id, page->genesis_hash)) {
      return std::optional<std::string>(*wrong);
    }
    if (page->rewound) {
      return std::optional<std::string>("the ledger's history is in doubt: its block " +
                                        std::to_string(cursor.next_height - 1) +
                                        " is not the final one this relay read; a person must look");
    }
    const PaymentCursor next{.next_height = page->next_height, .last_hash = page->last_hash};
    auto credits = store_->Count(target, ledger.GenesisHash(), page->transfers, next, now);
    if (!credits) {
      return credits.error();
    }
    for (const auto& c : *credits) {
      Log().info << "relay payments: credited " << c.account_id << " for " << c.periods << " period(s) by "
                 << c.reference << "; paid until " << c.paid_until_ms;
    }
    const bool caught_up = !page->finalized_height || next.next_height > *page->finalized_height;
    if (caught_up || next.next_height == cursor.next_height) {
      break;
    }
    cursor = next;
  }
  return std::optional<std::string>();
}

Roe<PaymentCursor> PaymentWatcher::StartFrom(PaymentLedger& ledger, const uint64_t pay_to, const LedgerStatus& status) {
  // An empty page from past the final height: its next height and last hash are the cursor (RP006).
  const uint64_t from = status.finalized_height ? *status.finalized_height + 1 : 0;
  auto page = ledger.TransfersTo(pay_to, from, "");
  if (!page) {
    return page.error();
  }
  if (auto wrong = WrongChain(ledger, page->network_id, page->genesis_hash)) {
    return Error(*wrong);
  }
  return PaymentCursor{.next_height = page->next_height, .last_hash = page->last_hash};
}

Roe<PaymentCursor> PaymentWatcher::StartCursor(const PaymentTarget& target) {
  if (auto now = Available(target.network); !now.available) {
    return Error(now.reason);
  }
  auto ledger = options_.ledger ? options_.ledger(target.network) : nullptr;
  if (!ledger) {
    return Error("no network card or setting for ledger network " + target.network);
  }
  auto status = ledger->Status();
  if (!status) {
    Failed(target.network, "the ledger node does not answer: " + status.error().message);
    return Error("the ledger node does not answer: " + status.error().message);
  }
  if (status->network_id != ledger->NetworkId()) {
    return Error("the ledger node serves network " + status->network_id + ", not " + target.network);
  }
  if (status->doubt) {
    return Error("the ledger's history is in doubt: " + *status->doubt);
  }
  // PAYMENT.md § What the relay counts: no quote while the `pay_to` account doesn't exist.
  auto exists = ledger->AccountExists(target.pay_to);
  if (!exists) {
    return Error("the ledger node can't say whether account " + std::to_string(target.pay_to) +
                 " exists: " + exists.error().message);
  }
  if (!*exists) {
    return Error("the offer's pay_to account " + std::to_string(target.pay_to) + " does not exist on " +
                 target.network);
  }
  auto start = StartFrom(*ledger, target.pay_to, *status);
  if (!start) {
    return start.error();
  }
  return start;
}

PaymentWatcher::Availability PaymentWatcher::Available(const std::string& network) const {
  {
    const std::lock_guard<std::mutex> lock(mu_);
    if (auto it = networks_.find(network); it != networks_.end()) {
      if (it->second.stopped) {
        return Availability{.available = false, .reason = *it->second.stopped};
      }
      if (it->second.failures >= kFailuresBeforeUnavailable) {
        return Availability{.available = false, .reason = it->second.last_failure};
      }
    }
  }
  if (!options_.ledger || !options_.ledger(network)) {
    return Availability{.available = false, .reason = "no network card or setting for ledger network " + network};
  }
  return Availability{};
}

void PaymentWatcher::Failed(const std::string& network, const std::string& why) {
  const std::lock_guard<std::mutex> lock(mu_);
  auto& n = networks_[network];
  n.last_failure = why;
  if (++n.failures == kFailuresBeforeUnavailable) {
    Log().warning << "relay payments: can't take payment on " << network << ": " << why;
  }
}

void PaymentWatcher::Stopped(const std::string& network, const std::string& why) {
  const std::lock_guard<std::mutex> lock(mu_);
  auto& n = networks_[network];
  if (n.stopped != why) {
    Log().warning << "relay payments: can't take payment on " << network << ": " << why;
  }
  n.stopped = why;
}

void PaymentWatcher::Succeeded(const std::string& network) {
  const std::lock_guard<std::mutex> lock(mu_);
  auto& n = networks_[network];
  if (n.stopped || n.failures >= kFailuresBeforeUnavailable) {
    Log().info << "relay payments: taking payment on " << network << " again";
  }
  n = NetworkState{.no_tail = n.no_tail};
}

void PaymentWatcher::TailUnread(const std::string& network, const std::string& why) {
  const std::lock_guard<std::mutex> lock(mu_);
  auto& n = networks_[network];
  if (!n.no_tail) {
    Log().warning << "relay payments: can't read " << network << " ahead of finality (" << why
                  << "): nobody is admitted before a payment is final";
  }
  n.no_tail = why;
}

void PaymentWatcher::TailRead(const std::string& network) {
  const std::lock_guard<std::mutex> lock(mu_);
  auto& n = networks_[network];
  if (n.no_tail) {
    Log().info << "relay payments: reading " << network << " ahead of finality again";
  }
  n.no_tail.reset();
}

} // namespace pp::node::relay
