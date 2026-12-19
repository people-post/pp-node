#pragma once

#include "node/mailbox/MailboxCalls.h"
#include "node/mailbox/MailboxSettings.h"
#include "node/mailbox/MailboxStore.h"
#include "node/relay/Periodic.h"
#include "node/relay/RelayService.h"
#include "common/metrics/MetricsRegistry.h"

#include <chrono>
#include "common/Error.h"

#include <memory>
#include <optional>
#include <string>
#include "node/Names.h"

/**
 * The mailbox capability (projects/node-services SV007; node-relay NR3): a service the relay serves, in its own
 * namespace (mailbox) like every node service.
 */
namespace pp::node::mailbox {
using namespace ::pp::core;

/**
 * The mailbox, a relay's store-and-forward service: it holds each registered account's mail until its devices fetch
 * it. It runs only while the relay role does and its settings enable it; then it opens its store (MailboxStore), adds
 * its calls (MailboxCalls: `send`, `poll_inbox`, `ack_inbox`, `clear_inbox`, `stream_history`, `watch`) to the role's
 * before it serves, and deletes an invitee's mail when the owner's revoke asks it to.
 *
 * Lifecycle: Start after the relay role; Stop before it.
 */
class MailboxService {
public:
  /** How often what is past its time is deleted (besides at every start). */
  static constexpr std::chrono::minutes kUpkeepInterval{10};

  struct Options {
    /** The service's own directory (its store): `<profile dir>/mailbox`. Created only when it runs. */
    std::string work_dir;
    MailboxSettings settings;
    /** For tests; empty: the system clock. */
    MailboxStore::Clock clock;
  };

  MailboxService() = default;
  ~MailboxService(); // Stop
  MailboxService(const MailboxService&) = delete;
  MailboxService& operator=(const MailboxService&) = delete;

  /**
   * Starts the mailbox when `relay` runs and the settings enable it (else does nothing): opens its store, refusing one
   * from a newer build. `relay` must outlive Stop.
   */
  Roe<void> Start(relay::RelayService& relay, Options options);
  /** Stops the service and closes its store. Idempotent. */
  void Stop();

  bool Started() const { return started_; }
  /** The open store while started; null otherwise. */
  MailboxStore* Store() const { return store_.get(); }
  /** Its calls while started; null otherwise. */
  const MailboxCalls* Calls() const { return calls_.get(); }
  /** Why the service ended on its own; none while it runs (or when it did not start). */
  std::optional<std::string> Failure() const;

private:
  bool started_ = false;
  Options options_;
  std::shared_ptr<MailboxStore> store_;
  std::unique_ptr<MailboxCalls> calls_;
  /** The relay's limits holder, where it set its own; cleared at Stop. */
  std::shared_ptr<relay::RelayLimitsNow> relay_limits_;
  relay::Periodic upkeep_;
  ScopedMetricsCollector metrics_;
};

} // namespace pp::node::mailbox
