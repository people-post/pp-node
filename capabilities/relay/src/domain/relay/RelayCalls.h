#pragma once

#include "common/Value.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr::relay {

/** The relay protocol over Amp (pp-specs contracts/relay/AMP.md): one channel per call, JSON frames. */
inline constexpr const char kRelayProtocolId[] = "/pp/rpc/relay/1.0.0";

/** A relay's answer: PROTOCOL.md § Refusals' status and code (none when accepted), and the HTTPS answer's body. */
struct RelayAnswer {
  int status = 200;
  std::string code;
  Object body;
};

/** A refusal of PROTOCOL.md § Refusals: its status from the table, `{error: detail}` as its body. */
RelayAnswer RelayRefusal(const std::string& code, const std::string& detail = {});

/**
 * A refusal with a status and no code, as the HTTPS relay answers a malformed call (400), a stale timestamp or a
 * signature that does not verify (401): `{error: detail}`.
 */
RelayAnswer RelayError(int status, const std::string& detail);

/** The answer frame: `{status, code?, body}` (AMP.md § Frames). */
std::vector<uint8_t> EncodeRelayAnswer(const RelayAnswer& answer);

/** One call's handler: who asked (the Amp session's PeerId) and the request's body. Runs on a worker. */
using RelayCallHandler = std::function<RelayAnswer(const std::string& peer_id, const Object& body)>;

/**
 * The calls a relay serves, by name (AMP.md § Frames: `op`), each added by the part that serves it: the relay role
 * its own (`relay_identity`, then registration), each service its calls (the mailbox's `send`, `poll_inbox`, …).
 * Route reads a request frame and answers it; not thread-safe while calls are added (add them all before serving).
 */
class RelayCallRouter {
public:
  /** Serves `op` with `handler`; a second Add for the same op replaces the first. */
  void Add(const std::string& op, RelayCallHandler handler);
  /** Stops serving `op` (a service that stops). */
  void Remove(const std::string& op);
  bool Serves(const std::string& op) const { return handlers_.contains(op); }

  /**
   * Answers one request frame `{op, body}` from `peer_id`. A frame that is not that JSON, or an op this relay does
   * not serve, is `relay_upgrade_required`: the client is newer than this relay (PROTOCOL.md § Refusals).
   */
  RelayAnswer Route(const std::string& peer_id, const std::vector<uint8_t>& frame) const;

private:
  std::map<std::string, RelayCallHandler> handlers_;
};

} // namespace pbr::relay
