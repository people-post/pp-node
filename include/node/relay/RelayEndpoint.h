#pragma once

#include "node/relay/RelayCalls.h"
#include "amp/L3/ChannelPolicy.h"
#include "common/Error.h"

#include <memory>
#include "node/Names.h"

namespace pp::mesh {
class MeshConnectivity;
} // namespace pp::mesh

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
 * It serves through the mesh's port for the protocol (MeshConnectivity::Port → MeshPort::Serve; lib-v2.0.0, pp-dude
 * capability-repos CR031 step 9: the MeshChatDeps form left with the mesh's chat port). The port binds each inbound
 * channel with InboundPolicy(), the policy the relay always served with, so a released client sees the same channel.
 *
 * Start serves before the protocol is advertised (the mesh refuses opens nothing serves); Stop stops serving. Both are
 * setup and teardown, on an app thread (never the mesh's io lane), while the mesh runs: Stop before the connectivity's
 * InvalidateAsyncOps and MeshHost::Stop. It serves a copy of the router taken at Start: a call still running on a
 * worker after Stop uses only that copy, so each handler must keep alive what it uses (a shared store, not a reference
 * to its service).
 */
class RelayEndpoint {
public:
  RelayEndpoint() = default;
  ~RelayEndpoint(); // Stop
  RelayEndpoint(const RelayEndpoint&) = delete;
  RelayEndpoint& operator=(const RelayEndpoint&) = delete;

  /**
   * Serve the relay protocol on `connectivity`'s wired mesh: its port for `/pp/rpc/relay/1.0.0`, its io lane (answers,
   * the request timeout, a held call's pings) and its `work` executor (the calls; inline when it has none). An error
   * when the connectivity is not wired (no mesh, or Amp down) or another port of the mesh serves the protocol already.
   * The connectivity must outlive the endpoint's Stop.
   */
  Roe<void> Start(mesh::MeshConnectivity& connectivity, RelayCallRouter router);
  /**
   * The policy each inbound channel is bound with: the control JSON policy, read more than once (InboundReplyPolicy),
   * with no read timeout (a held call receives nothing after its request; the request's own timeout is 8 s).
   */
  static pp::amp::ChannelPolicy InboundPolicy();
  /** Removes the handler; calls already on a worker still answer, later ones are not served. Idempotent. */
  void Stop();

  bool Serving() const { return state_ != nullptr; }

private:
  struct State;
  std::shared_ptr<State> state_;
};

} // namespace pp::node::relay
