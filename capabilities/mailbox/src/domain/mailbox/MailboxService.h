#pragma once

#include "domain/mailbox/MailboxSettings.h"
#include "domain/mailbox/MailboxStore.h"
#include "domain/relay/RelayService.h"
#include "common/Error.h"

#include <memory>
#include <optional>
#include <string>
#include "common/PbrCompat.h"

/**
 * The mailbox capability (projects/node-services SV007; node-relay NR3): a service the relay serves, in its own
 * namespace (pbr::mailbox) like every node service.
 */
namespace pbr::mailbox {

/**
 * The mailbox, a relay's store-and-forward service: it holds each registered account's mail until its devices fetch
 * it. It runs only while the relay role does and its settings enable it; then it opens its store (MailboxStore). NR3
 * plugs its calls (`send`, `poll_inbox`, `ack_inbox`, `clear_inbox`, `stream_history`, `watch`) into the role.
 *
 * Lifecycle: Start after the relay role; Stop before it.
 */
class MailboxService {
public:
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
  /** Why the service ended on its own; none while it runs (or when it did not start). */
  std::optional<std::string> Failure() const;

private:
  bool started_ = false;
  Options options_;
  std::unique_ptr<MailboxStore> store_;
};

} // namespace pbr::mailbox
