#pragma once

// The Amp pieces the node's tools share (projects/node-lab NL006): an Amp stack on a real UDP socket, pumped by the
// tool's own thread, as a device's thin client; and waiting on a mesh client's completion while pumping. The probe
// (one run per mode) and the lab client (a long-lived JSON-lines process) both link it.

#include "amp/L1/Clock.h"
#include "amp/L1/Types.h"
#include "amp/link/AmpStack.h"
#include "amp/link/Types.h"
#include "core/crypto/CryptoTypes.h"
#include "mesh/l4/circuit/client/CircuitClientCoordinator.h"
#include "mesh/l4/media_relay/MediaRelayTypes.h"
#include "mesh/l4/media_relay/client/MediaRelayClientCoordinator.h"

#include "common/Error.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace pp::node::tools {

/**
 * A tool's peer is a client of the node, as a device is: Amp's default budgets (on since pp-cpp-amp v8, the desktop
 * preset) guard what it receives, as they do a device's. What it hammers is the node, whose serving-node budgets are
 * the node's own; nothing a tool takes in (the node's channels to it, one per bridge or attach) nears its own.
 */
pp::amp::PeerLinkConfig MakeClientLinkConfig();

/** An Amp stack on a UDP socket, driven by whoever calls Pump (no thread of its own). */
struct AmpPeer {
  std::shared_ptr<pp::adp::WallClock> clock;
  std::unique_ptr<pp::amp::AmpStack> stack;
  std::string peer_id;
  std::string listen_ma;
  /** The stack's identity key (raw ML-DSA-65), the device key a card names. */
  pp::core::ByteVector identity_public_key;

  void Pump() {
    if (stack) {
      stack->Pump();
      stack->Tick();
    }
  }

  /** Amp's supported surface (docs/HOST_API.md in pp-cpp-amp): no link manager, link or mux. */
  pp::amp::AmpRuntime& Runtime() { return stack->Runtime(); }
};

void PumpPeers(const std::vector<AmpPeer*>& peers);

/** Pumps `peers` until `done()` or `timeout_ms`; whether it was done. */
template <typename Pred>
bool PumpUntil(const std::vector<AmpPeer*>& peers, Pred&& done, const int timeout_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (done()) {
      return true;
    }
    PumpPeers(peers);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return done();
}

/**
 * A new identity (random) on a socket bound to `bind_ep`, started; it takes inbound associations when asked. Its receive
 * buffer `receive_buffer_bytes` (0: the OS default).
 */
pp::Roe<std::unique_ptr<AmpPeer>> MakeAmpPeer(const pp::adp::IpEndpoint& bind_ep, bool accept_inbound,
                                              size_t receive_buffer_bytes = 0);

/** The failure type a mesh completion carries for `Result` (docs/ERRORS.md in pp-cpp-mesh). */
template <typename Result>
struct WaitFailure {
  using type = pp::Error;
};
template <>
struct WaitFailure<pp::mesh::CircuitTunnelBridgeResult> {
  using type = pp::mesh::CircuitClientCoordinator::Failure;
};
template <>
struct WaitFailure<pp::mesh::MediaRelayQuote> {
  using type = pp::mesh::MediaRelayFailure;
};
template <>
struct WaitFailure<pp::mesh::MediaRelayAttachResult> {
  using type = pp::mesh::MediaRelayFailure;
};

/** Why a completion is not a success: its failure, or none at all yet. */
template <typename T, typename E>
std::string WhyNot(const pp::ResultOrError<T, E>& result) {
  return result ? std::string("no answer") : result.error().message;
}

/**
 * A mesh client's completion, waited for by pumping. The answer is kept where the callback holds it too, so one that
 * comes after the wait is gone writes into memory that is still there: a mesh client that refuses a start at once
 * returns no id and still answers, posted to its io lane, and an answer can come after a wait that timed out.
 */
template <typename Result>
struct AsyncWait {
  using Failure = typename WaitFailure<Result>::type;
  using RoeT = pp::ResultOrError<Result, Failure>;
  struct Answer {
    std::atomic<bool> done{false};
    RoeT result = Pending();
  };
  std::shared_ptr<Answer> answer = std::make_shared<Answer>();
  std::atomic<bool>& done = answer->done;
  RoeT& result = answer->result;

  AsyncWait() = default;
  AsyncWait(const AsyncWait&) = delete;
  AsyncWait& operator=(const AsyncWait&) = delete;

  static Failure Pending() {
    Failure pending;
    pending.message = "pending";
    return pending;
  }

  std::function<void(RoeT)> Fn() {
    return [answer = answer](RoeT r) {
      answer->result = std::move(r);
      answer->done.store(true, std::memory_order_release);
    };
  }

  bool PumpUntilDone(const std::vector<AmpPeer*>& peers, const int timeout_ms = 10000) {
    return PumpUntil(peers, [this] { return done.load(std::memory_order_acquire); }, timeout_ms);
  }
};

} // namespace pp::node::tools
