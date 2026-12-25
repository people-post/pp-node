#include "tools/common/AmpPeer.h"

#include "amp/L1/OsUdpDatagramIo.h"
#include "amp/link/AdpMultiaddr.h"
#include "amp/link/PeerId.h"
#include "core/crypto/MlDsa.h"
#include "crypto/PeerId.h"
#include "crypto/Secret.h"

#include <utility>

namespace pp::node::tools {

pp::amp::PeerLinkConfig MakeClientLinkConfig() {
  pp::amp::PeerLinkConfig config;
  config.peer_id_from_identity = pp::amp::PeerIdFromIdentityKey;
  return config;
}

void PumpPeers(const std::vector<AmpPeer*>& peers) {
  for (auto* p : peers) {
    if (p) {
      p->Pump();
    }
  }
}

pp::Roe<std::unique_ptr<AmpPeer>> MakeAmpPeer(const pp::adp::IpEndpoint& bind_ep, const bool accept_inbound,
                                              const size_t receive_buffer_bytes) {
  auto keys = pp::crypto::MlDsa::GenerateKeyPair();
  if (!keys) {
    return keys.error();
  }
  auto peer_id = pp::crypto::PeerIdFromMlDsaPublicKey(keys->public_key);
  if (!peer_id) {
    return peer_id.error();
  }

  pp::adp::UdpSocketOptions socket_options;
  socket_options.receive_buffer_bytes = receive_buffer_bytes;
  auto bound = pp::adp::OsUdpDatagramIo::Bind(bind_ep, socket_options);
  if (!bound) {
    return bound.error();
  }

  auto peer = std::make_unique<AmpPeer>();
  peer->clock = std::make_shared<pp::adp::WallClock>();
  peer->peer_id = *peer_id;
  peer->identity_public_key = keys->public_key;

  // amp signs through one signer holding the key once, wiped when the stack lets it go (pp-cpp-amp v9.16.0).
  auto identity = pp::amp::MshIdentity::FromSecretKey(pp::crypto::SecretBytes::Take(std::move(keys->secret_key)),
                                                      std::move(keys->public_key));
  if (!identity) {
    return identity.error();
  }

  pp::amp::AmpStack::Config cfg;
  cfg.identity = std::move(*identity);
  cfg.local_peer_id = peer->peer_id;
  cfg.link_config = MakeClientLinkConfig();

  std::shared_ptr<pp::adp::DatagramIo> io = std::move(*bound);
  auto stack = pp::amp::AmpStack::Create(std::move(io), peer->clock, std::move(cfg));
  if (!stack) {
    return stack.error();
  }
  peer->stack = std::move(*stack);
  peer->stack->Start();
  peer->Runtime().SetAcceptInbound(accept_inbound);

  auto listen = pp::amp::FormatAdpMultiaddr(peer->stack->LocalEndpoint(), peer->peer_id);
  if (!listen) {
    return listen.error();
  }
  peer->listen_ma = *listen;
  peer->Runtime().SetLocalListenMultiaddrs({peer->listen_ma});
  return peer;
}

} // namespace pp::node::tools
