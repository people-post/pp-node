#include "domain/mailbox/MailboxService.h"

#include <utility>

namespace pbr::mailbox {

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
  auto store = MailboxStore::Open(options.work_dir, limits, options.clock);
  if (!store) {
    return store.error();
  }
  store_ = std::shared_ptr<MailboxStore>(std::move(*store));
  if (relay::RelayRegistrations* registrations = relay.Registrations()) {
    calls_ = std::make_unique<MailboxCalls>(MailboxCalls::Deps{
        .store = store_, .registrations = *registrations, .audience = relay.Audience(), .clock = options.clock});
    calls_->AddTo(relay.Calls());
    // A copy shares the calls' state, so the hook stays valid however long the relay keeps it.
    registrations->SetOnInviteRevoked([calls = *calls_](const std::string& invitee, const bool delete_mail) {
      if (delete_mail) {
        calls.DeleteMailOf(invitee);
      }
    });
  }
  options_ = std::move(options);
  started_ = true;
  return {};
}

void MailboxService::Stop() {
  started_ = false;
  calls_.reset();
  store_.reset();
}

std::optional<std::string> MailboxService::Failure() const {
  return std::nullopt;
}

} // namespace pbr::mailbox
