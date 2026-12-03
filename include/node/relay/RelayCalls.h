#pragma once

#include "core/types/ProtocolIds.h"

#include "common/Value.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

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
 * A refusal with a status and no code, as the HTTPS relay answers a malformed call (400), a stale timestamp or a
 * signature that does not verify (401): `{error: detail}`.
 */
RelayAnswer RelayError(int status, const std::string& detail);

/** The answer frame: `{status, code?, body}` (AMP.md § Frames). */
std::vector<uint8_t> EncodeRelayAnswer(const RelayAnswer& answer);

/** One call's handler: who asked (the Amp session's PeerId) and the request's body. Runs on a worker. */
using RelayCallHandler = std::function<RelayAnswer(const std::string& peer_id, const Object& body)>;

/**
 * The server's side of a held exchange (AMP.md § watch): frames it sends later, on any thread, while the channel is
 * open. The channel closes when the last holder lets go of it, or when the client goes.
 */
class RelayStream {
public:
  virtual ~RelayStream() = default;
  /** Sends one frame (`{op: "mail"}`); nothing once closed. */
  virtual void Send(const Object& frame) = 0;
  /** The channel is still open. */
  virtual bool Open() const = 0;
};

/**
 * A held call's handler: the refusal to answer with (the channel then closes), or none, having kept `stream` to
 * send on later. Runs on a worker.
 */
using RelayHeldHandler = std::function<std::optional<RelayAnswer>(const std::string& peer_id, const Object& body,
                                                                  std::shared_ptr<RelayStream> stream)>;

/**
 * The calls a relay serves, by name (AMP.md § Frames: `op`), each added by the part that serves it: the relay role
 * its own (`relay_identity`, then registration), each service its calls (the mailbox's `send`, `poll_inbox`, …).
 * Route reads a request frame and answers it; not thread-safe while calls are added (add them all before serving).
 */
class RelayCallRouter {
public:
  /** Serves `op` with `handler`; a second Add for the same op replaces the first. */
  void Add(const std::string& op, RelayCallHandler handler);
  /** Serves `op` as a held exchange (`watch`). */
  void AddHeld(const std::string& op, RelayHeldHandler handler);
  /** Stops serving `op` (a service that stops). */
  void Remove(const std::string& op);
  bool Serves(const std::string& op) const { return handlers_.contains(op) || held_.contains(op); }

  /**
   * Answers one request frame `{op, body}` from `peer_id`. A frame that is not that JSON, or an op this relay does
   * not serve, is `relay_upgrade_required`: the client is newer than this relay (PROTOCOL.md § Refusals).
   */
  RelayAnswer Route(const std::string& peer_id, const std::vector<uint8_t>& frame) const;

  /**
   * Route for a channel that may be held: a held op gets the stream `open_stream` makes, and none is returned while
   * its handler keeps it; any other request is answered as Route answers it.
   */
  std::optional<RelayAnswer> RouteMaybeHeld(const std::string& peer_id, const std::vector<uint8_t>& frame,
                                            const std::function<std::shared_ptr<RelayStream>()>& open_stream) const;

private:
  std::map<std::string, RelayCallHandler> handlers_;
  std::map<std::string, RelayHeldHandler> held_;
};

} // namespace pp::node::relay
