#include "node/relay/RelayEndpoint.h"

#include "common/Executor.h"
#include "common/ValueJson.h"
#include "mesh/host/MeshHost.h"

#include "amp/L3/ChannelPolicy.h"

#include <chrono>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace pp::node::relay {
using namespace ::pp::core;

RelayEndpoint::~RelayEndpoint() {
  Stop();
}

pp::amp::ServedProtocol RelayEndpoint::Protocol() {
  pp::amp::ServedProtocol protocol;
  protocol.protocol_id = core::kRpcRelayProtocolId;
  // No read timeout: a held call receives nothing after its request. Read more than once: a reply follows it.
  protocol.policy = pp::amp::ControlJsonChannelPolicy(std::chrono::milliseconds{0});
  protocol.policy.read_once = false;
  protocol.request_deadline = std::chrono::milliseconds{8000}; // the control channel's default read timeout
  protocol.max_held_per_peer = kMaxHeldPerPeer;
  protocol.max_held_total = kMaxHeldTotal;
  Object ping;
  ping.set("op", "ping");
  const std::string text = DumpJson(ping);
  protocol.held_keepalive = {std::chrono::milliseconds{30000}, {text.begin(), text.end()}}; // AMP.md § watch
  return protocol;
}

Roe<void> RelayEndpoint::Start(mesh::MeshHost& mesh, RelayCallRouter router, pp::amp::ServedProtocol protocol) {
  if (serving_) {
    return Error("relay endpoint already serving");
  }
  auto guest = mesh.AmpGuest();
  if (!guest) {
    return Error("relay endpoint: the mesh is not started");
  }
  pp::amp::RequestServerOptions options;
  if (auto work = mesh.Executors().work) {
    options.run_handler = [work = std::move(work)](std::function<void()> task) { work->Post(std::move(task)); };
  }
  auto server = std::make_unique<pp::amp::RequestServer>(std::move(*guest), std::move(options));
  auto served = server->Serve(std::move(protocol),
                              [router = std::make_shared<const RelayCallRouter>(std::move(router))](
                                  pp::amp::ServedRequest request, std::shared_ptr<pp::amp::ServedReply> reply) {
                                router->Serve(request.peer_id, request.body, reply, request.link);
                              });
  if (!served) {
    return Error("relay endpoint: " + served.error().message);
  }
  server_ = std::move(server);
  serving_ = true;
  return {};
}

void RelayEndpoint::Stop() {
  if (server_) {
    server_->Stop();
  }
  serving_ = false;
}

} // namespace pp::node::relay
