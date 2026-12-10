#include "node/relay/RelayEndpoint.h"

#include "common/Executor.h"
#include "common/SerialExecutor.h"
#include "common/ValueJson.h"
#include "amp/link/AmpGuest.h"
#include "amp/link/ProtocolPort.h"
#include "mesh/host/MeshHost.h"
#include "mesh/l4/shared/InboundReply.h"

#include "amp/L3/ChannelPolicy.h"
#include "amp/L3/ChannelSession.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace pp::node::relay {
using namespace ::pp::core;
namespace {

/** A channel's first frame must come this soon (the control channel's default read timeout). */
constexpr std::chrono::milliseconds kRequestTimeout{8000};
/** A held exchange says it is alive this often (AMP.md § watch). */
constexpr std::chrono::milliseconds kPingInterval{30000};

/** One inbound channel: its session until the request is taken, and whether the client went. */
struct Channel {
  std::shared_ptr<pp::amp::ChannelSession> session;
  std::atomic<bool> requested{false};
  std::atomic<bool> closed{false};
};

/** A held exchange's server side: frames through the channel's InboundReply, pings until it closes. */
class HeldStream final : public RelayStream, public std::enable_shared_from_this<HeldStream> {
public:
  HeldStream(std::shared_ptr<mesh::InboundReply> reply, std::shared_ptr<Channel> channel)
      : reply_(std::move(reply)), channel_(std::move(channel)) {}

  void Send(const Object& frame) override {
    if (!Open()) {
      return;
    }
    const std::string text = DumpJson(frame);
    reply_->Send({text.begin(), text.end()});
  }
  bool Open() const override { return !channel_->closed.load(std::memory_order_acquire); }

  /** Pings every kPingInterval while someone holds it and the channel is open. */
  void StartPings(std::function<void(std::chrono::milliseconds, std::function<void()>)> post_after) {
    post_after_ = std::move(post_after);
    SchedulePing();
  }

private:
  void SchedulePing() {
    if (!post_after_) {
      return;
    }
    post_after_(kPingInterval, [weak = weak_from_this()]() {
      if (const auto self = weak.lock(); self && self->Open()) {
        Object ping;
        ping.set("op", "ping");
        self->Send(ping);
        self->SchedulePing();
      }
    });
  }

  std::shared_ptr<mesh::InboundReply> reply_;
  std::shared_ptr<Channel> channel_;
  std::function<void(std::chrono::milliseconds, std::function<void()>)> post_after_;
};

} // namespace

struct RelayEndpoint::State {
  std::shared_ptr<pp::amp::ProtocolPort> port;
  /** The node's io lane: it outlives its runtime safely (a task posted after the runtime went runs nowhere). */
  std::shared_ptr<pp::SerialExecutor> lane;
  /** Where the calls run; null: inline (a mesh with no `work` executor). */
  std::shared_ptr<pp::Executor> work;
  RelayCallRouter router;
  std::atomic<bool> serving{true};

  void PostIo(std::function<void()> task) const { lane->Post(std::move(task)); }
  void PostAfter(const std::chrono::milliseconds delay, std::function<void()> task) const {
    (void)lane->PostAfter(delay, std::move(task));
  }
  void PostWork(std::function<void()> task) const {
    if (work) {
      work->Post(std::move(task));
    } else {
      task();
    }
  }
};

RelayEndpoint::~RelayEndpoint() {
  Stop();
}

pp::amp::ChannelPolicy RelayEndpoint::InboundPolicy() {
  // No read timeout on the channel: a held exchange (watch) receives nothing after its request. The request itself
  // must come within kRequestTimeout, or the channel is closed.
  pp::amp::ChannelPolicy policy = mesh::InboundReplyPolicy(pp::amp::ControlJsonChannelPolicy());
  policy.read_timeout = std::chrono::milliseconds{0};
  return policy;
}

Roe<void> RelayEndpoint::Start(mesh::MeshHost& mesh, RelayCallRouter router) {
  if (state_) {
    return Error("relay endpoint already serving");
  }
  const auto guest = mesh.AmpGuest();
  if (!guest) {
    return Error("relay endpoint: the mesh is not started");
  }
  auto state = std::make_shared<State>();
  state->port = guest->Port(core::kRpcRelayProtocolId, InboundPolicy());
  state->lane = guest->IoExecutor();
  if (!state->port || !state->lane) {
    return Error("relay endpoint: the mesh is not started");
  }
  state->work = mesh.Executors().work;
  state->router = std::move(router);
  const std::weak_ptr<State> weak = state;
  const bool served = state->port->Serve([weak](pp::amp::PortChannel inbound) {
    const auto s = weak.lock();
    if (!s || !s->serving.load(std::memory_order_acquire) || !inbound.session) {
      if (inbound.session) {
        inbound.session->Close(); // not ours any more: the channel closes, as an unserved one did
      }
      return;
    }
    auto channel = std::make_shared<Channel>();
    channel->session = inbound.session;
    const std::string peer_id = inbound.peer_id;
    inbound.session->SetClosedCallback([channel](const pp::amp::ChannelEnd&) {
      channel->closed.store(true, std::memory_order_release);
      channel->session.reset();
    });
    inbound.session->SetFrameHandler([weak, channel, peer_id](Roe<std::vector<uint8_t>> frame) -> bool {
      const auto s = weak.lock();
      if (channel->requested.exchange(true)) {
        return true; // one request per channel; a held one's later frames are ignored
      }
      auto session = std::move(channel->session);
      channel->session.reset();
      if (!s || !s->serving.load(std::memory_order_acquire) || !frame || !session) {
        return false; // not ours any more, or no request: the channel closes
      }
      auto reply = std::make_shared<mesh::InboundReply>(
          std::move(session), [lane = s->lane](std::function<void()> task) { lane->Post(std::move(task)); });
      s->PostWork([weak, reply, channel, peer_id, request = std::move(frame.value())]() {
        const auto s = weak.lock();
        if (!s || !s->serving.load(std::memory_order_acquire)) {
          return;
        }
        std::shared_ptr<HeldStream> held;
        const auto answer = s->router.RouteMaybeHeld(peer_id, request, [&]() {
          held = std::make_shared<HeldStream>(reply, channel);
          return held;
        });
        if (answer) {
          reply->Send(EncodeRelayAnswer(*answer)); // then the last owner of `reply` closes the channel
        } else if (held) {
          held->StartPings([lane = s->lane](std::chrono::milliseconds delay, std::function<void()> task) {
            (void)lane->PostAfter(delay, std::move(task));
          });
        }
      });
      return true;
    });
    s->PostAfter(kRequestTimeout, [channel, lane = s->lane]() {
      if (channel->requested.load(std::memory_order_acquire) || !channel->session) {
        return;
      }
      auto idle = std::move(channel->session);
      channel->session.reset();
      mesh::InboundReply(std::move(idle), [lane](std::function<void()> task) {
        lane->Post(std::move(task));
      }).Close(); // no request came: close the channel
    });
  });
  if (!served) {
    return Error("relay endpoint: another port serves " + std::string(core::kRpcRelayProtocolId));
  }
  state_ = std::move(state);
  return {};
}

void RelayEndpoint::Stop() {
  if (!state_) {
    return;
  }
  state_->serving.store(false, std::memory_order_release);
  state_->port->StopServing();
  state_.reset();
}

} // namespace pp::node::relay
