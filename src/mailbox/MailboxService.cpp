#include "node/mailbox/MailboxService.h"

#include <utility>

namespace pp::node::mailbox {
using namespace ::pp::core;

MailboxService::~MailboxService() {
  Stop();
}

Roe<void> MailboxService::Start(relay::RelayService& relay, Options options) {
  if (started_) {
    return Error("mailbox already started");
  }
  if (!relay.Started() || !options.settings.enabled) {
    return {};
  }
  MailboxLimits limits;
  limits.retention_days = options.settings.retention_days;
  limits.max_records = options.settings.max_records;
  limits.max_bytes = options.settings.max_bytes;
  limits.max_total_bytes = options.settings.max_total_bytes;
  auto store = MailboxStore::Open(options.work_dir, limits, options.clock);
  if (!store) {
    return store.error();
  }
  store_ = std::shared_ptr<MailboxStore>(std::move(*store));
  if (relay::RelayRegistrations* registrations = relay.Registrations()) {
    calls_ = std::make_unique<MailboxCalls>(MailboxCalls::Deps{
        .store = store_, .registrations = *registrations, .audience = relay.Audience(), .clock = options.clock});
    calls_->AddTo(relay.Calls());
    // The registrations keep the hook as long as they live, and the calls hold the registrations: the hook holds the
    // store weakly, so neither keeps the other past the relay. The relay's call router holds the calls, and with them
    // the store, until the relay stops (after this service, NodeServicesSlot::Stop): while the relay can take a revoke,
    // the hook finds the store.
    registrations->AddOnInviteRevoked(
        [store = std::weak_ptr<MailboxStore>(store_)](const std::string& invitee, const bool delete_mail) {
          if (const auto held = store.lock(); held && delete_mail) {
            (void)held->DeleteMailbox(invitee);
          }
        });
  }
  // What it enforces, for `offers`' `limits` and the check of what an offer promises (relay-payment RP009, RP010).
  relay_limits_ = relay.Limits();
  if (relay_limits_) {
    relay_limits_->SetMailbox(core::RelayMailboxLimits{.retention_days = static_cast<uint32_t>(limits.retention_days),
                                                       .max_records = static_cast<uint64_t>(limits.max_records),
                                                       .max_bytes = static_cast<uint64_t>(limits.max_bytes)});
  }
  // Upkeep: what is past its time goes every few minutes, not only at the next start.
  upkeep_.Start(kUpkeepInterval, [store = store_]() { (void)store->Expire(); });
  metrics_ = ScopedMetricsCollector(
      MetricsRegistry::Global(),
      [store = store_, calls = calls_ ? std::optional<MailboxCalls>(*calls_) : std::nullopt](MetricsRegistry& r) {
        if (const auto totals = store->TotalsNow()) {
          r.Gauge("pp_mailbox_records", "Records waiting in the mailbox, every account's")
              .Set(static_cast<double>(totals->records));
          r.Gauge("pp_mailbox_bytes",
                  "Bytes of the records waiting in the mailbox (the node's budget is node.mailbox.max_total_bytes)")
              .Set(static_cast<double>(totals->bytes));
          r.Gauge("pp_mailbox_accounts", "Accounts with mail waiting").Set(static_cast<double>(totals->mailboxes));
        }
        if (calls) {
          r.Gauge("pp_mailbox_watches", "Watches open (devices told of new mail at once)")
              .Set(static_cast<double>(calls->WatchingTotal()));
        }
      });
  options_ = std::move(options);
  started_ = true;
  return {};
}

void MailboxService::Stop() {
  if (relay_limits_) {
    relay_limits_->SetMailbox(std::nullopt);
    relay_limits_.reset();
  }
  metrics_.Reset();
  upkeep_.Stop();
  started_ = false;
  if (calls_) {
    calls_->EndWatches(); // before the mesh stops: the endpoint's copy of the calls outlives this
  }
  calls_.reset();
  store_.reset();
}

std::optional<std::string> MailboxService::Failure() const {
  return std::nullopt;
}

} // namespace pp::node::mailbox
