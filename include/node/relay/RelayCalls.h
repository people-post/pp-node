#pragma once

#include "core/types/ProtocolIds.h"

#include "amp/link/LinkIdentity.h"

#include "common/Value.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "node/Names.h"

namespace pp::amp {
class ServedReply;
} // namespace pp::amp

namespace pp::node::relay {
using namespace ::pp::core;

// The relay protocol over Amp (pp-specs contracts/relay/AMP.md; core::kRpcRelayProtocolId): one channel per call, JSON
// frames.

/** A relay's answer: PROTOCOL.md § Refusals' status and code (none when accepted), and the HTTPS answer's body. */
struct RelayAnswer {
  int status = 200;
  std::string code;
  Object body;
};

/** A refusal of PROTOCOL.md § Refusals: its status from the table, `{error: detail}` as its body. */
RelayAnswer RelayRefusal(const std::string& code, const std::string& detail = {});

/**
 * `payment_unavailable` with `body.reason` (PAYMENT.md § Refusals: `no_network`, `ledger_unreachable`, `wrong_network`,
 * `history_in_doubt`, `no_account`); none when `reason` is empty.
 */
RelayAnswer RelayPaymentUnavailable(std::string_view reason, const std::string& detail);

/**
 * A refusal with a status and no code, as the HTTPS relay answers a malformed call (400), a stale timestamp or a
 * signature that does not verify (401): `{error: detail}`.
 */
RelayAnswer RelayError(int status, const std::string& detail);

/** The answer frame: `{status, code?, body}` (AMP.md § Frames). */
std::vector<uint8_t> EncodeRelayAnswer(const RelayAnswer& answer);

/** One call's handler: who asked (the Amp session's PeerId) and the request's body. Runs on a worker. */
using RelayCallHandler = std::function<RelayAnswer(const std::string& peer_id, const Object& body)>;

/** Who asked, and the Amp link the call came on (invalid when the caller is not on Amp: tests, Route). */
struct RelayCaller {
  std::string peer_id;
  pp::amp::LinkHandle link;
};
/** A call's handler that needs the link it came on (the store moves bytes on direct links only). Runs on a worker. */
using RelayLinkedHandler = std::function<RelayAnswer(const RelayCaller& caller, const Object& body)>;

/**
 * A held call's handler (AMP.md § watch): its answer (a refusal; the channel then closes), or none, having held `reply`
 * (ServedReply::Hold) and kept it to send on later. A Hold refused (past the endpoint's held caps) is answered in the
 * protocol: `rate_limited`. Runs on a worker.
 */
using RelayHeldHandler = std::function<std::optional<RelayAnswer>(const std::string& peer_id, const Object& body,
                                                                  const std::shared_ptr<pp::amp::ServedReply>& reply)>;

/**
 * The calls a relay serves, by name (AMP.md § Frames: `op`), each added by the part that serves it: the relay role
 * its own (`relay_identity`, then registration), each service its calls (the mailbox's `send`, `poll_inbox`, …).
 * Route reads a request frame and answers it; not thread-safe while calls are added (add them all before serving).
 */
/**
 * Asked before a served op's handler (a held one's too): an answer refuses the call with it (e.g. `busy` while the relay
 * is about to restart); none lets the handler answer.
 */
using RelayCallGate = std::function<std::optional<RelayAnswer>(const std::string& op)>;

class RelayCallRouter {
public:
  /** Serves `op` with `handler`; a second Add for the same op replaces the first. */
  void Add(const std::string& op, RelayCallHandler handler);
  /** Serves `op` with a handler told the call's link. */
  void AddLinked(const std::string& op, RelayLinkedHandler handler);
  /** Serves `op` as a held exchange (`watch`). */
  void AddHeld(const std::string& op, RelayHeldHandler handler);
  /** Stops serving `op` (a service that stops). */
  void Remove(const std::string& op);
  bool Serves(const std::string& op) const {
    return handlers_.contains(op) || linked_.contains(op) || held_.contains(op);
  }
  /** Sets the gate every served call passes (set before the router serves; it is read without a lock). */
  void SetGate(RelayCallGate gate) { gate_ = std::move(gate); }

  /**
   * Answers one request frame `{op, body}` from `peer_id`. A frame that is not that JSON, or an op this relay does
   * not serve, is `relay_upgrade_required`: the client is newer than this relay (PROTOCOL.md § Refusals).
   */
  RelayAnswer Route(const std::string& peer_id, const std::vector<uint8_t>& frame, pp::amp::LinkHandle link = {}) const;

  /**
   * Serves one request on its channel (RelayEndpoint's handler): a held op's handler gets `reply`; any other request,
   * and a held op's refusal, is answered on it as Route answers.
   */
  void Serve(const std::string& peer_id, const std::vector<uint8_t>& frame,
             const std::shared_ptr<pp::amp::ServedReply>& reply, pp::amp::LinkHandle link = {}) const;

private:
  std::map<std::string, RelayCallHandler> handlers_;
  std::map<std::string, RelayLinkedHandler> linked_;
  std::map<std::string, RelayHeldHandler> held_;
  RelayCallGate gate_;
};

} // namespace pp::node::relay
