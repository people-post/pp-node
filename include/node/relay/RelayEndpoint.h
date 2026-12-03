#pragma once

#include "node/relay/RelayCalls.h"
#include "mesh/host/MeshPorts.h"
#include "common/Error.h"

#include <memory>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/**
 * The relay protocol's Amp binding (pp-specs contracts/relay/AMP.md): serves `/pp/rpc/relay/1.0.0` on the node's
 * mesh links. Each inbound channel carries one call: the first frame is the request, the first frame back its answer
 * (from the router), then the channel closes. The frame arrives on the IO lane; the call runs on a worker, never on
 * the lane (no SQLite or signature check there), and its answer hops back through InboundReply.
 *
 * A held call (`watch`, AMP.md) keeps its channel open instead: its handler keeps the RelayStream and sends on it
 * later; the endpoint pings it every 30 s while it is open. A channel that sends no request within 8 s is closed.
 *
 * Start binds the handler before the protocol is advertised (the mesh refuses opens nothing serves); Stop removes it.
 * It serves a copy of the router taken at Start: a call still running on a worker after Stop uses only that copy, so
 * each handler must keep alive what it uses (a shared store, not a reference to its service).
 */
class RelayEndpoint {
public:
  RelayEndpoint() = default;
  ~RelayEndpoint(); // Stop
  RelayEndpoint(const RelayEndpoint&) = delete;
  RelayEndpoint& operator=(const RelayEndpoint&) = delete;

  Roe<void> Start(mesh::MeshChatDeps deps, RelayCallRouter router);
  /** Removes the handler; calls already on a worker still answer, later ones are not served. Idempotent. */
  void Stop();

  bool Serving() const { return state_ != nullptr; }

private:
  struct State;
  std::shared_ptr<State> state_;
};

} // namespace pp::node::relay
