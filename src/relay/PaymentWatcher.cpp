#include "node/relay/PaymentWatcher.h"

#include "common/Logger.h"
#include "common/Utilities.h"

#include <utility>
#include <variant>

namespace pp::node::relay {
using namespace ::pp::core;
namespace {

auto Log() {
  return logging::getLogger("pp-node");
}

using Reason = core::RelayPaymentUnavailableReason;

PaymentWatcher::Availability Unavailable(const Reason code, std::string why) {
  return PaymentWatcher::Availability{.available = false, .reason = std::move(why), .code = code};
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

// What a ledger's fault means for taking payment: why the relay stops; none for a read that failed (counted as one) or
// one still catching up.
std::optional<PaymentWatcher::Availability> StopFor(const Error& error) {
  switch (LedgerFaultOf(error).value_or(LedgerFault::kUnreachable)) {
    case LedgerFault::kWrongNetwork:
      return Unavailable(Reason::kWrongNetwork, error.message);
    case LedgerFault::kInDoubt:
      return Unavailable(Reason::kHistoryInDoubt,
                         "the ledger's history is in doubt: " + error.message + "; a person must look");
    case LedgerFault::kStale:
      return Unavailable(Reason::kLedgerUnreachable, error.message);
    case LedgerFault::kUnreachable:
    case LedgerFault::kCatchingUp:
      break;
  }
  return std::nullopt;
}

bool CatchingUp(const Error& error) {
  return LedgerFaultOf(error) == LedgerFault::kCatchingUp;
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
  // A network a quote or offer was refused on while its ledger caught up: followed here, on this thread with a
  // pass's budget, so the payer's next try finds it read. Nothing is open there, so nothing is counted or kept.
  std::vector<std::string> wanted;
  {
    const std::lock_guard<std::mutex> lock(mu_);
    std::erase_if(wanted_, [&](const auto& w) { return w.second <= now || by_network.contains(w.first); });
    for (const auto& [network, _] : wanted_) {
      wanted.push_back(network);
    }
  }
  for (const auto& network : wanted) {
    auto ledger = options_.ledger ? options_.ledger(network) : nullptr;
    auto status = ledger ? ledger->Status() : Roe<LedgerStatus>(Error("no ledger"));
    if (!status && CatchingUp(status.error())) {
      continue; // read on next pass
    }
    const std::lock_guard<std::mutex> lock(mu_);
    wanted_.erase(network); // read up, or failing: the next call says so itself
  }
}

void PaymentWatcher::Want(const std::string& network) {
  const std::lock_guard<std::mutex> lock(mu_);
  wanted_[network] = Now() + kWantedMs;
}

void PaymentWatcher::ReadNetwork(const std::string& network, const std::vector<uint64_t>& pay_tos, const int64_t now) {
  auto ledger = options_.ledger ? options_.ledger(network) : nullptr;
  if (!ledger) {
    Stopped(network, Unavailable(Reason::kNoNetwork, "no network card or setting for ledger network " + network));
    return;
  }
  auto status = ledger->Status();
  if (!status) {
    if (CatchingUp(status.error())) {
      return; // a part of a long run read; the rest next pass
    }
    if (auto why = StopFor(status.error())) {
      Stopped(network, std::move(*why));
      return;
    }
    Failed(network, "the ledger node does not answer: " + status.error().message);
    return;
  }
  if (status->network_id != ledger->NetworkId()) {
    Stopped(network, Unavailable(Reason::kWrongNetwork,
                                 "the ledger node serves network " + status->network_id + ", not " + network));
    return;
  }
  for (const uint64_t pay_to : pay_tos) {
    auto read = ReadTarget(*ledger, PaymentTarget{.network = network, .pay_to = pay_to}, *status, now);
    if (!read) {
      Failed(network, "reading transfers to " + std::to_string(pay_to) + ": " + read.error().message);
      return;
    }
    if (*read) {
      Stopped(network, std::move(**read));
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
    if (!page && CatchingUp(page.error())) {
      return; // what was seen stands until the tail is read
    }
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

Roe<std::optional<PaymentWatcher::Availability>> PaymentWatcher::ReadTarget(PaymentLedger& ledger,
                                                                            const PaymentTarget& target,
                                                                            const LedgerStatus& status,
                                                                            const int64_t now) {
  auto held = store_->Cursor(target);
  if (!held) {
    return held.error();
  }
  if (!*held) {
    // A reference is always kept with its cursor (PutQuote); start one should a store have lost it.
    const CursorStart start = StartFrom(ledger, target.pay_to, status);
    if (const auto* why = std::get_if<Availability>(&start)) {
      if (why->code == Reason::kLedgerUnreachable) {
        return Error(why->reason);
      }
      return std::optional<Availability>(*why);
    }
    const auto& cursor = std::get<PaymentCursor>(start);
    Log().warning << "relay payments: no cursor for " << target.network << " account " << target.pay_to
                  << "; reading from block " << cursor.next_height;
    if (auto put = store_->PutCursor(target, cursor); !put) {
      return put.error();
    }
    return std::optional<Availability>();
  }
  PaymentCursor cursor = **held;
  for (int i = 0; i < options_.max_pages; ++i) {
    auto page = ledger.TransfersTo(target.pay_to, cursor.next_height, cursor.last_hash);
    if (!page) {
      if (CatchingUp(page.error())) {
        break;
      }
      if (auto why = StopFor(page.error())) {
        return std::optional<Availability>(std::move(*why));
      }
      return page.error();
    }
    if (auto wrong = WrongChain(ledger, page->network_id, page->genesis_hash)) {
      return std::optional<Availability>(Unavailable(Reason::kWrongNetwork, *wrong));
    }
    if (page->rewound) {
      return std::optional<Availability>(
          Unavailable(Reason::kHistoryInDoubt, "the ledger's history is in doubt: its block " +
                                                   std::to_string(cursor.next_height - 1) +
                                                   " is not the final one this relay read; a person must look"));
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
  return std::optional<Availability>();
}

PaymentWatcher::CursorStart PaymentWatcher::StartFrom(PaymentLedger& ledger, const uint64_t pay_to,
                                                      const LedgerStatus& status) {
  // An empty page from past the final height: its next height and last hash are the cursor (RP006).
  const uint64_t from = status.finalized_height ? *status.finalized_height + 1 : 0;
  auto page = ledger.TransfersTo(pay_to, from, "");
  if (!page) {
    if (auto why = StopFor(page.error())) {
      return std::move(*why);
    }
    if (CatchingUp(page.error())) {
      Want(ledger.NetworkId());
      return Unavailable(Reason::kLedgerUnreachable,
                         "the relay is reading the ledger (" + page.error().message + "); try again shortly");
    }
    return Unavailable(Reason::kLedgerUnreachable, "the ledger node does not answer: " + page.error().message);
  }
  if (auto wrong = WrongChain(ledger, page->network_id, page->genesis_hash)) {
    return Unavailable(Reason::kWrongNetwork, *wrong);
  }
  return PaymentCursor{.next_height = page->next_height, .last_hash = page->last_hash};
}

PaymentWatcher::Checked PaymentWatcher::CheckAccount(const PaymentTarget& target) {
  auto ledger = options_.ledger ? options_.ledger(target.network) : nullptr;
  if (!ledger) {
    return Checked{
        .why = Unavailable(Reason::kNoNetwork, "no network card or setting for ledger network " + target.network)};
  }
  // A glance: a short read, never a wait behind a pass; a long run is the passes' to read (Want).
  auto status = ledger->Glance();
  if (!status) {
    if (auto why = StopFor(status.error())) {
      return Checked{.why = std::move(*why)};
    }
    if (CatchingUp(status.error())) {
      Want(target.network);
      return Checked{.why =
                         Unavailable(Reason::kLedgerUnreachable, "the relay is reading the ledger (" +
                                                                     status.error().message + "); try again shortly")};
    }
    const std::string why = "the ledger node does not answer: " + status.error().message;
    Failed(target.network, why);
    return Checked{.why = Unavailable(Reason::kLedgerUnreachable, why)};
  }
  if (status->network_id != ledger->NetworkId()) {
    return Checked{.why = Unavailable(Reason::kWrongNetwork, "the ledger node serves network " + status->network_id +
                                                                 ", not " + target.network)};
  }
  auto exists = ledger->AccountExists(target.pay_to);
  if (!exists) {
    if (auto why = StopFor(exists.error())) {
      return Checked{.why = std::move(*why)};
    }
    if (CatchingUp(exists.error())) {
      Want(target.network);
      return Checked{.why =
                         Unavailable(Reason::kLedgerUnreachable, "the relay is reading the ledger (" +
                                                                     exists.error().message + "); try again shortly")};
    }
    return Checked{.why = Unavailable(Reason::kLedgerUnreachable, "the ledger node can't say whether account " +
                                                                      std::to_string(target.pay_to) +
                                                                      " exists: " + exists.error().message)};
  }
  if (!*exists) {
    return Checked{.why = Unavailable(Reason::kNoAccount, "the pay_to account " + std::to_string(target.pay_to) +
                                                              " does not exist on " + target.network)};
  }
  return Checked{.ledger = std::move(ledger), .status = std::move(*status)};
}

PaymentWatcher::CursorStart PaymentWatcher::StartCursor(const PaymentTarget& target) {
  if (auto now = Available(target.network); !now.available) {
    return now;
  }
  // PAYMENT.md § What the relay counts: no quote while the `pay_to` account doesn't exist.
  Checked checked = CheckAccount(target);
  if (!checked.ledger) {
    return std::move(checked.why);
  }
  return StartFrom(*checked.ledger, target.pay_to, checked.status);
}

PaymentWatcher::Availability PaymentWatcher::CheckPayTo(const PaymentTarget& target) {
  return CheckAccount(target).why;
}

std::optional<LedgerStatus> PaymentWatcher::Held(const std::string& network) const {
  auto ledger = options_.ledger ? options_.ledger(network) : nullptr;
  return ledger ? ledger->Held() : std::nullopt;
}

PaymentWatcher::Availability PaymentWatcher::Available(const std::string& network) const {
  {
    const std::lock_guard<std::mutex> lock(mu_);
    if (auto it = networks_.find(network); it != networks_.end()) {
      if (it->second.stopped) {
        return *it->second.stopped;
      }
      if (it->second.failures >= kFailuresBeforeUnavailable) {
        return Unavailable(Reason::kLedgerUnreachable, it->second.last_failure);
      }
    }
  }
  if (!options_.ledger || !options_.ledger(network)) {
    return Unavailable(Reason::kNoNetwork, "no network card or setting for ledger network " + network);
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

void PaymentWatcher::Stopped(const std::string& network, Availability why) {
  const std::lock_guard<std::mutex> lock(mu_);
  auto& n = networks_[network];
  if (!n.stopped || n.stopped->reason != why.reason) {
    Log().warning << "relay payments: can't take payment on " << network << ": " << why.reason;
  }
  n.stopped = std::move(why);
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
