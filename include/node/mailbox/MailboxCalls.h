#pragma once

#include "node/mailbox/MailboxStore.h"
#include "node/relay/RelayCalls.h"
#include "node/relay/RelayRegistrations.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include "node/Names.h"

namespace pp::node::mailbox {
using namespace ::pp::core;

/** A record's body (its sealed record) is at most this large (pp-specs contracts/relay/AMP.md § Limits). */
inline constexpr size_t kMaxRecordBytes = 128 * 1024;
/** A poll or history page's bodies stop past this, so the answer fits one Amp message (256 KiB) as base64. */
inline constexpr size_t kPageBodyBudgetBytes = 32 * 1024;
inline constexpr size_t kPollMaxRecords = 100;
inline constexpr size_t kHistoryMaxLimit = 100;
/** A stranger's first contacts: per sender and recipient, and per recipient, each hour. */
inline constexpr size_t kStrangerPerPairPerHour = 10;
inline constexpr size_t kStrangerPerRecipientPerHour = 30;
/** Sends per sender each minute, and from one Amp peer for senders not registered here (the HTTPS relay's). */
inline constexpr size_t kSendsPerAccountPerMinute = 120;
inline constexpr size_t kUnverifiedSendsPerPeerPerMinute = 120;

/**
 * The mailbox's calls (pp-specs contracts/relay/PROTOCOL.md, AMP.md; projects/node-relay NR3), answering as the HTTPS
 * relay's messenger does: `send`, `poll_inbox`, `ack_inbox` (it deletes nothing, as siblings share one mailbox; it
 * marks records read, and read ones make room when the mailbox is full), `clear_inbox`, `stream_history`, and the held
 * `watch`, told `{op: "mail"}` when mail arrives. Callers are checked with the relay's registrations; a recipient
 * must take mail (registered, not collect-only). Thread-safe: its calls run on workers.
 */
class MailboxCalls {
public:
  struct Deps {
    std::shared_ptr<MailboxStore> store;
    relay::RelayRegistrations registrations;
    /** The relay's PeerId: the audience of signed calls. */
    std::string audience;
    /** Epoch milliseconds; empty: the system clock. */
    std::function<int64_t()> clock;
  };

  explicit MailboxCalls(Deps deps);

  /** Adds the calls to `router` (before the relay serves). */
  void AddTo(relay::RelayCallRouter& router) const;
  /** Deletes `account`'s waiting mail (the owner's `invite-revoke` with `delete_mail`). */
  void DeleteMailOf(const std::string& account) const;
  /**
   * Closes every watch and holds no more (a later one is answered `busy`): the mailbox stops, before the mesh does, as
   * a held call is its holder's to close.
   */
  void EndWatches() const;
  /** How many watches are open for `account` (tests, status). */
  size_t Watching(const std::string& account) const;
  /** How many watches are open in all (metrics). */
  size_t WatchingTotal() const;

private:
  struct State;
  std::shared_ptr<State> state_;
};

/** `c1:<seq>` in base64url, as the HTTPS relay's cursors (opaque to clients). */
std::string EncodeCursor(uint64_t seq);
/** A cursor's seq; empty or unreadable (another relay's) is the start, 0. */
uint64_t DecodeCursor(const std::string& cursor);

} // namespace pp::node::mailbox
