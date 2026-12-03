#include "node/relay/RelayEndpoint.h"

#include "common/ValueJson.h"
#include "mesh/l4/shared/InboundReply.h"

#include "amp/L3/ChannelPolicy.h"
#include "amp/L3/ChannelSession.h"

#include <atomic>
#include <chrono>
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
  mesh::IChatPeerLinks* links = nullptr;
  mesh::MeshIoContext io;
  RelayCallRouter router;
  std::atomic<bool> serving{true};
};

RelayEndpoint::~RelayEndpoint() {
  Stop();
}

Roe<void> RelayEndpoint::Start(mesh::MeshChatDeps deps, RelayCallRouter router) {
  if (state_) {
    return Error("relay endpoint already serving");
  }
  auto state = std::make_shared<State>();
  state->links = &deps.links;
  state->io = deps.io;
  state->router = std::move(router);
  const std::weak_ptr<State> weak = state;
  deps.links.SetProtocolHandler(
      core::kRpcRelayProtocolId,
      [weak](const pp::amp::LinkHandle handle, const std::string& peer_id, const uint32_t channel_id) {
        const auto s = weak.lock();
        if (!s || !s->serving.load(std::memory_order_acquire)) {
          return;
        }
        // No read timeout on the channel: a held exchange (watch) receives nothing after its request. The request itself
        // must come within kRequestTimeout, or the channel is closed.
        auto channel = std::make_shared<Channel>();
        pp::amp::ChannelPolicy policy = mesh::InboundReplyPolicy(pp::amp::ControlJsonChannelPolicy());
        policy.read_timeout = std::chrono::milliseconds{0};
        auto session = s->links->BindChannelOnLink(
            handle, channel_id, policy,
            [weak, channel, peer_id](Roe<std::vector<uint8_t>> frame) -> bool {
              const auto s = weak.lock();
              if (channel->requested.exchange(true)) {
                return true; // one request per channel; a held one's later frames are ignored
              }
              auto session = std::move(channel->session);
              channel->session.reset();
              if (!s || !s->serving.load(std::memory_order_acquire) || !frame || !session) {
                return false; // not ours any more, or no request: the channel closes
              }
              auto reply = std::make_shared<mesh::InboundReply>(std::move(session), s->io.post_io);
              s->io.post_worker([weak, reply, channel, peer_id, request = std::move(frame.value())]() {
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
                  held->StartPings(s->io.post_after);
                }
              });
              return true;
            },
            [channel](const char*) {
              channel->closed.store(true, std::memory_order_release);
              channel->session.reset();
            });
        channel->session = session;
        if (s->io.post_after) {
          s->io.post_after(kRequestTimeout, [channel, post_io = s->io.post_io]() {
            if (channel->requested.load(std::memory_order_acquire) || !channel->session) {
              return;
            }
            auto idle = std::move(channel->session);
            channel->session.reset();
            mesh::InboundReply(std::move(idle), post_io).Close(); // no request came: close the channel
          });
        }
      });
  state_ = std::move(state);
  return {};
}

void RelayEndpoint::Stop() {
  if (!state_) {
    return;
  }
  state_->serving.store(false, std::memory_order_release);
  state_->links->RemoveProtocolHandler(core::kRpcRelayProtocolId);
  state_.reset();
}

} // namespace pp::node::relay
