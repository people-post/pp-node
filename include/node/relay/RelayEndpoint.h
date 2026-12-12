#pragma once

#include "node/relay/RelayCalls.h"
#include "amp/link/RequestServer.h"
#include "common/Error.h"

#include <memory>
#include "node/Names.h"

namespace pp::mesh {
class MeshHost;
} // namespace pp::mesh

namespace pp::node::relay {
using namespace ::pp::core;

/**
 * The relay protocol's Amp binding (pp-specs contracts/relay/AMP.md): serves `/pp/rpc/relay/1.0.0` on the node's
 * mesh links through Amp's request/reply server (pp-cpp-amp's RequestServer on the mesh's guest view; pp-specs
 * mesh-node-boundary MB004). It only answers, never reaches anyone, so it takes "a protocol on a link" — no reach layer.
 * Each inbound channel carries one call: the first frame is the request (later ones are ignored), the first frame back
 * its answer (from the router), then the channel closes. A channel that sends no request within 8 s is closed without
 * a word. The call runs on the mesh's `work` executor, never on the io lane (no SQLite or signature check there).
 *
 * A held call (`watch`, AMP.md) keeps its channel open instead: its handler holds the ServedReply and sends on it later;
 * the server sends `{"op":"ping"}` on it every 30 s while it is open. Held calls are capped (Protocol()); a watch past
 * the caps is answered `rate_limited`.
 *
 * Start serves before the protocol is advertised (the mesh refuses opens nothing serves); Stop stops new opens only:
 * a call in progress is still answered, and a held call stays with its holder, who closes it. Both are setup and
 * teardown, on an app thread (never the mesh's io lane), while the mesh runs: Stop before MeshHost::Stop, and every
 * held call closed before it too (the mailbox's Stop). It serves a copy of the router taken at Start: a call still
 * running on a worker after Stop uses only that copy, so each handler must keep alive what it uses (a shared store, not
 * a reference to its service).
 */
class RelayEndpoint {
public:
  RelayEndpoint() = default;
  ~RelayEndpoint(); // Stop
  RelayEndpoint(const RelayEndpoint&) = delete;
  RelayEndpoint& operator=(const RelayEndpoint&) = delete;

  /**
   * The relay protocol as served, its wire unchanged: the policy is the control JSON policy, read more than once, with
   * no read timeout (a held call receives nothing after its request); the request within 8 s; held calls at most
   * kMaxHeldPerPeer per peer and kMaxHeldTotal in all, pinged with `{"op":"ping"}` every 30 s. Channels receiving a
   * request are not capped by count (Amp's per-peer open budget applies); a message is at most the policy's 256 KiB.
   */
  static pp::amp::ServedProtocol Protocol();
  /** Held calls (watches) a peer may keep open at once, and all peers together. */
  static constexpr size_t kMaxHeldPerPeer = 8;
  static constexpr size_t kMaxHeldTotal = 16384;

  /**
   * Serve the relay protocol on `mesh`'s node: Amp's port for `/pp/rpc/relay/1.0.0` from its guest view, the calls on its
   * `work` executor (on its io lane when it has none). `protocol` is Protocol() but in tests (a shorter ping). An
   * error when Amp is down or another port of the node serves the protocol already. The mesh must keep running until
   * the endpoint's Stop.
   */
  Roe<void> Start(mesh::MeshHost& mesh, RelayCallRouter router, pp::amp::ServedProtocol protocol = Protocol());
  /** Stops new opens; calls in progress still answer, held ones stay with their holders. Idempotent. */
  void Stop();

  bool Serving() const { return serving_; }

private:
  /** Kept after Stop until the next Start or the end: a call in progress may still hold its channel. */
  std::unique_ptr<pp::amp::RequestServer> server_;
  bool serving_ = false;
};

} // namespace pp::node::relay
