#include "domain/relay/RelayEndpoint.h"

#include "mesh/l4/shared/InboundReply.h"

#include "amp/L3/ChannelPolicy.h"
#include "amp/L3/ChannelSession.h"

#include <atomic>
#include <string>
#include <utility>
#include <vector>

namespace pbr::relay {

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
  deps.links.SetProtocolHandler(kRelayProtocolId, [weak](const pp::amp::LinkHandle handle, const std::string& peer_id,
                                                         const uint32_t channel_id) {
    const auto s = weak.lock();
    if (!s || !s->serving.load(std::memory_order_acquire)) {
      return;
    }
    // The session holds its frame handler; the handler reaches the session through this slot, emptied once the
    // request is taken (InboundReply holds it then) or the channel closes, so nothing keeps the session alive.
    auto slot = std::make_shared<std::shared_ptr<pp::amp::ChannelSession>>();
    auto session = s->links->BindChannelOnLink(
        handle, channel_id, mesh::InboundReplyPolicy(pp::amp::ControlJsonChannelPolicy()),
        [weak, slot, peer_id](Roe<std::vector<uint8_t>> frame) -> bool {
          const auto s = weak.lock();
          auto session = std::move(*slot);
          slot->reset();
          if (!s || !s->serving.load(std::memory_order_acquire) || !frame || !session) {
            return false; // not ours any more, or no request: the channel closes
          }
          auto reply = std::make_shared<mesh::InboundReply>(std::move(session), s->io.post_io);
          s->io.post_worker([weak, reply, peer_id, request = std::move(frame.value())]() {
            if (const auto s = weak.lock(); s && s->serving.load(std::memory_order_acquire)) {
              reply->Send(EncodeRelayAnswer(s->router.Route(peer_id, request)));
            }
            // The last owner of `reply` closes the channel, after the answer (one call per channel).
          });
          return true;
        },
        [slot](const char*) { slot->reset(); });
    *slot = std::move(session);
  });
  state_ = std::move(state);
  return {};
}

void RelayEndpoint::Stop() {
  if (!state_) {
    return;
  }
  state_->serving.store(false, std::memory_order_release);
  state_->links->RemoveProtocolHandler(kRelayProtocolId);
  state_.reset();
}

} // namespace pbr::relay
