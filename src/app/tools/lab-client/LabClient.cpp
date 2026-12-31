#include "tools/lab-client/LabClient.h"

#include "amp/L3/ChannelPolicy.h"
#include "amp/L3/ChannelSession.h"
#include "amp/link/AdpMultiaddr.h"
#include "core/base/Iso8601.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/HybridKem.h"
#include "core/crypto/RelayId.h"
#include "core/crypto/TypedBlob.h"
#include "core/net/RegistrationSignPayload.h"
#include "core/net/RelayMailboxSignPayload.h"
#include "core/net/certificate/NodeRelayRecords.h"
#include "core/net/certificate/RelayCertificate.h"
#include "core/net/certificate/RelayOwnership.h"
#include "core/people/AccountCard.h"
#include "core/people/CardKeys.h"
#include "core/people/OwnedRelays.h"
#include "core/people/RelayGrantSigner.h"
#include "core/types/ProtocolIds.h"
#include "crypto/PeerId.h"
#include "mesh/l4/shared/MediaFrame.h"
#include "mesh/l4/shared/ProductChannelPolicies.h"

#include "common/ExtArea.h"
#include "common/ValueJson.h"

#include <sodium.h>

// pp-cpp-mesh v13.5 tells a seat who publishes in its session (`publishers`). The client builds at each mesh tag the lab
// crosses (an old seat is this source at an older tag, tools/lab/build_old_seat.sh): where the mesh has no such op, the
// seat neither offers it nor answers its fields.
#if __has_include("mesh/l4/media_relay/MediaRelayPublishers.h")
#define PP_NODE_LAB_PUBLISHERS 1
#else
#define PP_NODE_LAB_PUBLISHERS 0
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

namespace pp::node::lab {
namespace {

using ::pp::common::Array;
using ::pp::common::DumpJson;
using ::pp::common::TryParseObject;
using ::pp::common::Value;

constexpr int64_t kDayMs = 24LL * 60 * 60 * 1000;
/** The lab's records: one stream, its index keys counted per device. */
constexpr char kLabStream[] = "lab";
/**
 * A reservation lasts what its request asks (the relay caps it at a minute): held 30 s and renewed every 10 s, as the
 * mesh's rendezvous holds a park (CircuitRendezvousCoordinator::kParkReserveHoldMs).
 */
constexpr int kParkHoldMs = 30000;
constexpr auto kParkRenewEvery = std::chrono::seconds(10);
/** A bridge's first frame names the dialer, so the device it reaches can say whom it serves. */
constexpr char kHelloPrefix[] = "hello:";
/** A seat's frames: audio (channel 0, forwarded as they come), an Opus frame's size, every 20 ms unless told. */
constexpr uint16_t kMediaChannel = 0;
constexpr int kMediaFrameBytes = 120;

int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

int64_t ElapsedMs(const std::chrono::steady_clock::time_point since) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - since).count();
}

std::string Text(const Object& o, const char* key) {
  return o.getString(key).value_or("");
}

int Int(const Object& o, const char* key, const int fallback) {
  return static_cast<int>(o.getIf<int64_t>(key).value_or(fallback));
}

Object Event(const std::string& name) {
  Object o;
  o.set("event", name);
  return o;
}

Object Fail(const std::string& name, const std::string& error) {
  Object o = Event(name);
  o.set("ok", false);
  o.set("error", error);
  return o;
}

/** A circuit failure's code, as the relay's refusals are named (snake case). */
const char* CircuitErrName(const mesh::CircuitTunnelErr err) {
  switch (err) {
    case mesh::CircuitTunnelErr::Ok:
      return "ok";
    case mesh::CircuitTunnelErr::NotStarted:
      return "not_started";
    case mesh::CircuitTunnelErr::BadRequest:
      return "bad_request";
    case mesh::CircuitTunnelErr::RelayNoEndpoint:
      return "relay_no_endpoint";
    case mesh::CircuitTunnelErr::RelayLinkFailed:
      return "relay_link_failed";
    case mesh::CircuitTunnelErr::ChannelFailed:
      return "channel_failed";
    case mesh::CircuitTunnelErr::Timeout:
      return "timeout";
    case mesh::CircuitTunnelErr::Closed:
      return "closed";
    case mesh::CircuitTunnelErr::Aborted:
      return "aborted";
    case mesh::CircuitTunnelErr::BadReply:
      return "bad_reply";
    case mesh::CircuitTunnelErr::TargetNotReserved:
      return "target_not_reserved";
    case mesh::CircuitTunnelErr::TargetUnreachable:
      return "target_unreachable";
    case mesh::CircuitTunnelErr::RelayBusy:
      return "relay_busy";
    case mesh::CircuitTunnelErr::RelayRefused:
      return "relay_refused";
    case mesh::CircuitTunnelErr::VersionMismatch:
      return "version_mismatch";
    case mesh::CircuitTunnelErr::Generic:
      break;
  }
  return "generic";
}

/** A media relay failure's code (snake case, as the circuit's). */
const char* MediaErrName(const mesh::MediaRelayErr err) {
  switch (err) {
    case mesh::MediaRelayErr::Ok:
      return "ok";
    case mesh::MediaRelayErr::NotStarted:
      return "not_started";
    case mesh::MediaRelayErr::BadRequest:
      return "bad_request";
    case mesh::MediaRelayErr::HopNoEndpoint:
      return "hop_no_endpoint";
    case mesh::MediaRelayErr::LinkFailed:
      return "link_failed";
    case mesh::MediaRelayErr::ChannelFailed:
      return "channel_failed";
    case mesh::MediaRelayErr::Timeout:
      return "timeout";
    case mesh::MediaRelayErr::Closed:
      return "closed";
    case mesh::MediaRelayErr::Aborted:
      return "aborted";
    case mesh::MediaRelayErr::BadReply:
      return "bad_reply";
    case mesh::MediaRelayErr::NotAttached:
      return "not_attached";
    case mesh::MediaRelayErr::HopBusy:
      return "hop_busy";
    case mesh::MediaRelayErr::HopRefused:
      return "hop_refused";
    case mesh::MediaRelayErr::AuthFailed:
      return "auth_failed";
    case mesh::MediaRelayErr::UnknownQuote:
      return "unknown_quote";
    case mesh::MediaRelayErr::QuoteDeclined:
      return "quote_declined";
    case mesh::MediaRelayErr::VersionMismatch:
      return "version_mismatch";
    case mesh::MediaRelayErr::KeyFull:
      return "key_full";
    case mesh::MediaRelayErr::NoSeatAnswer:
      return "no_seat_answer";
    case mesh::MediaRelayErr::Generic:
      break;
  }
  return "generic";
}

const char* MediaLossName(const mesh::MediaRelayClientLoss loss) {
  switch (loss) {
    case mesh::MediaRelayClientLoss::TransportLost:
      return "transport_lost";
    case mesh::MediaRelayClientLoss::Replaced:
      return "replaced";
    case mesh::MediaRelayClientLoss::Detached:
      break;
  }
  return "detached";
}

const char* PathKindName(const pp::amp::LinkPathKind kind) {
  return kind == pp::amp::LinkPathKind::Direct ? "direct" : "relayed";
}

std::vector<uint8_t> Bytes(const std::string& text) {
  return {text.begin(), text.end()};
}

/** An echo frame: its sequence number (4 bytes, big-endian), then filler to `size`. */
std::vector<uint8_t> EchoFrame(const uint32_t seq, const size_t size) {
  std::vector<uint8_t> frame(std::max<size_t>(size, 4), 0x5a);
  frame[0] = static_cast<uint8_t>(seq >> 24);
  frame[1] = static_cast<uint8_t>(seq >> 16);
  frame[2] = static_cast<uint8_t>(seq >> 8);
  frame[3] = static_cast<uint8_t>(seq);
  return frame;
}

std::optional<uint32_t> EchoSeq(const std::vector<uint8_t>& frame) {
  if (frame.size() < 4 || std::memcmp(frame.data(), kHelloPrefix, std::min<size_t>(frame.size(), 6)) == 0) {
    return std::nullopt;
  }
  return (static_cast<uint32_t>(frame[0]) << 24) | (static_cast<uint32_t>(frame[1]) << 16) |
         (static_cast<uint32_t>(frame[2]) << 8) | static_cast<uint32_t>(frame[3]);
}

core::ProviderBytesSigner RawSigner(const core::ByteVector& secret) {
  return [secret](const core::ByteVector& bytes) -> Roe<std::string> {
    auto signature = core::MlDsa::Sign(secret, bytes);
    if (!signature) {
      return signature.error();
    }
    return core::Base64Encode(*signature);
  };
}

} // namespace

// --- The account --------------------------------------------------------------------------------------------------

Roe<LabAccount> LabAccount::FromSeed(const core::ByteVector& seed) {
  if (seed.size() != crypto::kMlDsa65SeedBytes) {
    return Error("an account seed is " + std::to_string(crypto::kMlDsa65SeedBytes) + " bytes");
  }
  LabAccount account;
  auto signing = core::MlDsa::GenerateKeyPairFromSeed(seed);
  if (!signing) {
    return signing.error();
  }
  account.signing = std::move(*signing);
  core::ByteVector kem_seed = seed;
  kem_seed.insert(kem_seed.end(), seed.begin(), seed.end());
  auto kem = core::HybridKem::GenerateKeyPairFromSeed(kem_seed);
  if (!kem) {
    return kem.error();
  }
  account.kem_public_key = kem->public_key;
  auto typed = core::TypedSigningPublicKey(account.signing.public_key);
  auto typed_kem = core::TypedKemPublicKey(account.kem_public_key);
  auto id = core::AccountIdFromMlDsaPublicKey(account.signing.public_key);
  if (!typed || !typed_kem || !id) {
    return Error("the account's keys do not encode");
  }
  account.public_key_b64 = core::Base64Encode(*typed);
  account.kem_public_key_b64 = core::Base64Encode(*typed_kem);
  account.id = *id;
  return account;
}

std::string LabAccount::SignTyped(const core::ByteVector& bytes) const {
  auto signature = core::SignTyped(signing.secret_key, bytes);
  return signature ? core::Base64Encode(*signature) : std::string();
}

Roe<std::string> LabAccount::SignBare(const core::ByteVector& bytes) const {
  return RawSigner(signing.secret_key)(bytes);
}

// --- Bridges and watches ------------------------------------------------------------------------------------------

/** A bridge this device opened through a node. */
struct LabClient::Outbound {
  mesh::CircuitTunnelId id;
  std::string peer; // the PeerId bridged to
  std::shared_ptr<pp::amp::ChannelSession> session;
  std::vector<std::vector<uint8_t>> received;
  bool closed = false;
};

/** A bridge opened to this device (its echo protocol). */
struct LabClient::Inbound {
  std::string peer; // the dialer, from its hello; the node until then
  std::shared_ptr<pp::amp::ChannelSession> session;
  std::vector<std::vector<uint8_t>> to_echo;
  bool closed = false;
};

/** A held `watch` call: its channel, and what it heard. */
struct LabClient::Watch {
  std::string node;
  std::shared_ptr<pp::amp::ChannelSession> session;
  std::vector<std::string> frames;
  bool ended = false;
  bool closed = false;
};

/**
 * The seat (`media_attach`): where, as what, and what it heard and sent. Its frames and its end are told on the io lane
 * (this device's pumping thread), its frames are sent from a thread of its own (`media_send`), so all of it is under
 * `mu` or atomic. It outlives each attach: a reattach goes on counting the same streams.
 */
struct LabClient::Media {
  struct Rx {
    int64_t frames = 0;     // since the last media_stats
    int64_t max_gap_ms = 0; // the longest wait between two of its frames, since the last media_stats
    int64_t lost = 0;       // seqs skipped and never late (frames lost on the way), since the last media_stats
    int64_t heard_ms = -1;  // from the last attach to its first frame after it
    std::optional<std::chrono::steady_clock::time_point> last;
    uint32_t last_seq = 0;
  };
  std::mutex mu;
  std::string node;
  std::string session;
  bool receive_only = false;
  std::chrono::steady_clock::time_point attached_at;
  std::map<uint32_t, Rx> rx;
  /** Why the seat ended other than by media_detach (transport_lost, replaced); empty while it holds. */
  std::string ended;
  /** Who else publishes in the session, as the relay told this seat (`publishers`), and each change since the last
   * media_stats: the stream, joined or left, ms after the last attach. */
  std::set<uint32_t> publishers;
  struct PublisherEvent {
    uint32_t stream = 0;
    bool joined = false;
    int64_t ms = 0;
  };
  std::vector<PublisherEvent> publisher_events;
  /** The stream this seat publishes on. */
  std::atomic<uint32_t> stream{0};
  std::thread sender;
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> seq{0};
  std::atomic<int64_t> sent{0};
  int64_t sent_reported = 0;

  void Told(const uint32_t stream, const bool joined) {
    const std::lock_guard<std::mutex> lock(mu);
    if (joined) {
      publishers.insert(stream);
    } else {
      publishers.erase(stream);
    }
    publisher_events.push_back(
        {stream, joined,
         std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - attached_at)
             .count()});
  }

  void Heard(const mesh::MediaDataFrame& frame) {
    const auto now = std::chrono::steady_clock::now();
    const std::lock_guard<std::mutex> lock(mu);
    Rx& r = rx[frame.stream_id];
    if (r.last) {
      r.max_gap_ms =
          std::max<int64_t>(r.max_gap_ms, std::chrono::duration_cast<std::chrono::milliseconds>(now - *r.last).count());
      if (frame.seq > r.last_seq + 1) {
        r.lost += frame.seq - r.last_seq - 1;
      } else if (frame.seq < r.last_seq && r.lost > 0) {
        --r.lost; // a late frame, counted lost when the one after it came
      }
    }
    if (r.heard_ms < 0) {
      r.heard_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - attached_at).count();
    }
    r.last = now;
    r.last_seq = std::max(r.last_seq, frame.seq);
    ++r.frames;
  }
};

LabClient::LabClient(Options options, Emit emit) : options_(std::move(options)), emit_(std::move(emit)) {}

LabClient::~LabClient() {
  Stop();
}

Object LabClient::Start() {
  core::ByteVector seed = options_.account_seed;
  if (seed.empty()) {
    seed.resize(crypto::kMlDsa65SeedBytes);
    randombytes_buf(seed.data(), seed.size());
  }
  auto account = LabAccount::FromSeed(seed);
  if (!account) {
    return Fail("ready", "account: " + account.error().message);
  }
  account_ = std::move(*account);
  auto peer = tools::MakeAmpPeer(pp::adp::IpEndpoint::V4(0, 0, 0, 0, options_.port), /*accept_inbound=*/true,
                                 options_.udp_receive_buffer_bytes);
  if (!peer) {
    return Fail("ready", "amp: " + peer.error().message);
  }
  peer_ = std::move(*peer);
  circuit_ = std::make_unique<mesh::CircuitClientCoordinator>(peer_->Runtime());
  circuit_->Start();
  store_ = std::make_unique<LabStore>(LabStore::Deps{
      .runtime = &peer_->Runtime(),
      .circuit = circuit_.get(),
      .account = &*account_,
      .until = [this](const std::function<bool()>& done, const int timeout_ms) { return Until(done, timeout_ms); },
      .turn = [this] { Turn(); }});
  media_ = std::make_unique<mesh::MediaRelayClientCoordinator>(peer_->Runtime());
  media_->Start();
  seat_ = std::make_shared<Media>();
  media_->AddClientTransportLostObserver([weak = std::weak_ptr<Media>(seat_)](mesh::MediaRelayClientLoss loss) {
    if (const auto seat = weak.lock(); seat && loss != mesh::MediaRelayClientLoss::Detached) {
      const std::lock_guard<std::mutex> lock(seat->mu);
      seat->ended = MediaLossName(loss);
    }
  });
#if PP_NODE_LAB_PUBLISHERS
  media_->SetPublisherHandler([weak = std::weak_ptr<Media>(seat_)](uint32_t stream, bool joined) {
    if (const auto seat = weak.lock()) {
      seat->Told(stream, joined);
    }
  });
#endif
  ServeEcho();
  for (const std::string& seed_ma : options_.seeds) {
    Object endpoint;
    const auto parsed = pp::amp::ParseAdpMultiaddr(seed_ma);
    if (!parsed || parsed->peer_id.empty()) {
      return Fail("ready", "a seed is not an address with a PeerId: " + seed_ma);
    }
    endpoint.set("peer", parsed->peer_id);
    endpoint.set("multiaddr", seed_ma);
    if (const Object answer = Endpoint(endpoint); !answer.getIf<bool>("ok").value_or(false)) {
      return Fail("ready", "seed: " + Text(answer, "error"));
    }
  }
  Object ready = Event("ready");
  ready.set("ok", true);
  ready.set("peer_id", peer_->peer_id);
  ready.set("account", account_->id);
  ready.set("listen", pp::common::makeArray({Value(peer_->listen_ma)}));
  return ready;
}

void LabClient::Stop() {
  if (media_) {
    StopSending();
    media_->Detach();
    media_->Stop();
    media_.reset();
  }
  if (store_) {
    store_->Stop();
    store_.reset();
  }
  if (circuit_) {
    circuit_->Stop();
    circuit_.reset();
  }
  for (auto& [id, in] : inbound_) {
    if (in->session) {
      in->session->CloseQuiet();
    }
  }
  inbound_.clear();
  outbound_.clear();
  for (auto& watch : watches_) {
    if (watch->session) {
      watch->session->CloseQuiet();
    }
  }
  watches_.clear();
  if (peer_ && peer_->stack) {
    peer_->stack->Stop();
  }
  peer_.reset();
}

void LabClient::ServeEcho() {
  pp::amp::AmpRuntime& runtime = peer_->Runtime();
  runtime.SetProtocolHandler(
      kLabEchoProtocol, [this, &runtime](pp::amp::LinkHandle handle, const std::string& remote, uint32_t channel_id) {
        auto in = std::make_shared<Inbound>();
        in->peer = remote;
        std::weak_ptr<Inbound> weak = in;
        auto session = runtime.BindChannel(
            handle, channel_id, pp::amp::CircuitTunnelChannelPolicy(),
            [weak](Roe<std::vector<uint8_t>> frame) {
              const auto held = weak.lock();
              if (!held) {
                return false;
              }
              if (!frame) {
                held->closed = true;
                return false;
              }
              const std::string text(frame->begin(), frame->end());
              if (text.rfind(kHelloPrefix, 0) == 0) {
                held->peer = text.substr(std::strlen(kHelloPrefix));
              }
              held->to_echo.push_back(std::move(*frame)); // sent after the pump, never from inside it
              return true;
            },
            [weak](const pp::amp::ChannelEnd&) {
              if (const auto held = weak.lock()) {
                held->closed = true;
              }
            });
        if (!session) {
          return;
        }
        in->session = std::move(session);
        const std::string id = "in-" + std::to_string(next_tunnel_++);
        inbound_[id] = in;
        std::cerr << "lab-client: a bridge opened to this device (" << id << ")" << std::endl;
      });
}

void LabClient::Turn() {
  if (!peer_) {
    return;
  }
  peer_->Pump();
  const auto now = std::chrono::steady_clock::now();
  for (auto& [node, renew_at] : parks_) {
    if (now >= renew_at) {
      (void)circuit_->StartReserve(node, {}, kParkHoldMs);
      renew_at = now + kParkRenewEvery;
    }
  }
  for (auto& [id, in] : inbound_) {
    if (!in->session || in->closed) {
      in->to_echo.clear();
      continue;
    }
    for (auto& frame : in->to_echo) {
      (void)in->session->Send(std::move(frame));
    }
    in->to_echo.clear();
  }
  for (auto& watch : watches_) {
    for (const std::string& frame : watch->frames) {
      const auto parsed = TryParseObject(frame);
      if (!parsed) {
        continue;
      }
      const std::string op = Text(*parsed, "op");
      if (op == "mail") {
        pending_events_.push_back(Event("mail"));
      } else if (op != "ping" && !watch->ended) {
        // A refusal (`{status, code, body}`): the relay ends the watch.
        Object end = Event("watch_end");
        const std::string code = Text(*parsed, "code");
        end.set("reason",
                code.empty() ? "status " + std::to_string(parsed->getIf<int64_t>("status").value_or(0)) : code);
        pending_events_.push_back(end);
        watch->ended = true;
      }
    }
    watch->frames.clear();
    if (watch->closed && !watch->ended) {
      Object end = Event("watch_end");
      end.set("reason", "closed");
      pending_events_.push_back(end);
      watch->ended = true;
    }
  }
  std::erase_if(watches_, [](const auto& w) { return w->ended; });
  for (const Object& event : pending_events_) {
    emit_(event);
  }
  pending_events_.clear();
}

bool LabClient::Until(const std::function<bool()>& done, const int timeout_ms) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    if (done()) {
      return true;
    }
    Turn();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return done();
}

std::optional<std::string> LabClient::Associate(const std::string& peer, const int timeout_ms) {
  auto done = std::make_shared<std::optional<std::string>>();
  auto finished = std::make_shared<bool>(false);
  peer_->Runtime().EnsureAssociation(peer, [done, finished](pp::amp::LinkRoe assoc) {
    if (!assoc) {
      *done = assoc.error().message.empty() ? std::string("refused") : assoc.error().message;
    }
    *finished = true;
  });
  if (!Until([&] { return *finished; }, timeout_ms)) {
    peer_->Runtime().AbortInflightDial(peer);
    return std::string("timeout");
  }
  return *done;
}

// --- Commands -----------------------------------------------------------------------------------------------------

Object LabClient::Handle(const Object& command) {
  const std::string name = Text(command, "cmd");
  std::cerr << "lab-client: " << name << std::endl;
  if (name == "quit") {
    quit_ = true;
    Object o = Event("quit");
    o.set("ok", true);
    return o;
  }
  if (name == "endpoint") {
    return Endpoint(command);
  }
  if (name == "dial") {
    return Dial(command);
  }
  if (name == "park") {
    return Park(command);
  }
  if (name == "bridge") {
    return Bridge(command);
  }
  if (name == "bridge_echo") {
    return BridgeEcho(command);
  }
  if (name == "bridge_close") {
    return BridgeClose(command);
  }
  if (name == "bridges") {
    return Bridges();
  }
  if (name == "snapshot") {
    return Snapshot();
  }
  if (name == "relay_identity") {
    return RelayIdentity(command);
  }
  if (name == "card") {
    return Card(command);
  }
  if (name == "invite") {
    return Invite(command);
  }
  if (name == "grant") {
    return Grant(command);
  }
  if (name == "relay_register") {
    return RelayRegister(command);
  }
  if (name == "offer_set") {
    return OfferSet(command);
  }
  if (name == "pay_quote") {
    return PayQuote(command);
  }
  if (name == "receipt_renew") {
    return ReceiptRenew(command);
  }
  if (name == "invite_revoke") {
    return InviteRevoke(command);
  }
  if (name == "send") {
    return Send(command);
  }
  if (name == "poll") {
    return Poll(command);
  }
  if (name == "ack") {
    return Ack(command);
  }
  if (name == "watch") {
    return StartWatch(command);
  }
  if (name == "media_quote") {
    return MediaQuote(command);
  }
  if (name == "media_attach") {
    return MediaAttach(command);
  }
  if (name == "media_subscribe") {
    return MediaSubscribe(command);
  }
  if (name == "media_send") {
    return MediaSend(command);
  }
  if (name == "media_stop") {
    return MediaStop();
  }
  if (name == "media_stats") {
    return MediaStats();
  }
  if (name == "media_detach") {
    return MediaDetach();
  }
  if (LabStore::Handles(name)) {
    return store_->Handle(command);
  }
  // A newer lab's command (NL004): said, not ignored.
  return Fail(name.empty() ? "error" : name, "unknown command");
}

Object LabClient::Endpoint(const Object& command) {
  const std::string peer = Text(command, "peer");
  const std::string multiaddr = Text(command, "multiaddr");
  if (peer.empty() || multiaddr.empty()) {
    return Fail("endpoint", "peer and multiaddr are needed");
  }
  auto& addrs = endpoints_[peer];
  if (std::find(addrs.begin(), addrs.end(), multiaddr) == addrs.end()) {
    addrs.push_back(multiaddr);
  }
  if (auto registered = peer_->Runtime().RegisterEndpoints(peer, addrs); !registered) {
    return Fail("endpoint", registered.error().message);
  }
  Object o = Event("endpoint");
  o.set("ok", true);
  return o;
}

Object LabClient::Dial(const Object& command) {
  const std::string peer = Text(command, "peer");
  const auto began = std::chrono::steady_clock::now();
  const auto failed = Associate(peer, Int(command, "timeout_ms", 10000));
  Object o = Event("dial");
  o.set("ok", !failed.has_value());
  o.set("ms", ElapsedMs(began));
  if (failed) {
    o.set("error", *failed);
  }
  return o;
}

Object LabClient::Park(const Object& command) {
  const std::string node = Text(command, "node");
  const int timeout_ms = Int(command, "timeout_ms", 15000);
  const auto began = std::chrono::steady_clock::now();
  if (const auto failed = Associate(node, timeout_ms)) {
    return Fail("park", "associate: " + *failed);
  }
  // A device that can only be reached through the node keeps its link up while idle, and holds a reservation.
  peer_->Runtime().MarkWarm(node);
  tools::AsyncWait<mesh::CircuitTunnelBridgeResult> wait;
  // A reserve refused at its start still answers through `wait` (posted to the io lane): its reason is reported below.
  (void)circuit_->StartReserve(node, wait.Fn(), kParkHoldMs);
  if (!Until([&] { return wait.done.load(); }, timeout_ms + 2000) || !wait.result) {
    Object o = Fail("park", "reserve: " + tools::WhyNot(wait.result));
    if (!wait.result) {
      o.set("code", CircuitErrName(wait.result.error().GetCode()));
    }
    return o;
  }
  parks_[node] = std::chrono::steady_clock::now() + kParkRenewEvery;
  Object o = Event("park");
  o.set("ok", true);
  o.set("ms", ElapsedMs(began));
  return o;
}

Object LabClient::Bridge(const Object& command) {
  const std::string node = Text(command, "node");
  const std::string to = Text(command, "to");
  const int timeout_ms = Int(command, "timeout_ms", 10000);
  const auto began = std::chrono::steady_clock::now();
  mesh::CircuitBridgeTarget target;
  target.target_peer_id = to;
  target.target_multiaddr = Text(command, "multiaddr"); // none: by PeerId only
  target.target_protocol = kLabEchoProtocol;
  auto out = std::make_shared<Outbound>();
  out->peer = to;
  std::weak_ptr<Outbound> weak = out;
  tools::AsyncWait<mesh::CircuitTunnelBridgeResult> wait;
  out->id = circuit_->StartBridge(
      node, target,
      [weak](Roe<std::vector<uint8_t>> frame) {
        const auto held = weak.lock();
        if (!held || !frame) {
          return false;
        }
        held->received.push_back(std::move(*frame));
        return true;
      },
      [weak](const pp::amp::ChannelEnd&) {
        if (const auto held = weak.lock()) {
          held->closed = true;
        }
      },
      wait.Fn(), timeout_ms);
  // A bridge refused at its start (no id) still answers through `wait`: its reason is reported below.
  if (!Until([&] { return wait.done.load(); }, timeout_ms + 2000) || !wait.result) {
    Object o = Fail("bridge", tools::WhyNot(wait.result));
    if (!wait.result) {
      o.set("code", CircuitErrName(wait.result.error().GetCode()));
    } else {
      o.set("code", "timeout"); // this client's own wait, past the circuit's
    }
    o.set("ms", ElapsedMs(began));
    circuit_->CancelTunnel(out->id);
    return o;
  }
  out->session = wait.result->session;
  if (!out->session) {
    circuit_->CancelTunnel(out->id);
    return Fail("bridge", "bridged without a session");
  }
  // The bridge carries bytes both ways before it counts: its hello, echoed by the device it reached.
  const std::vector<uint8_t> hello = Bytes(kHelloPrefix + peer_->peer_id);
  (void)out->session->Send(hello);
  const int left = std::max(1000, timeout_ms - static_cast<int>(ElapsedMs(began)));
  if (!Until([&] { return std::find(out->received.begin(), out->received.end(), hello) != out->received.end(); },
             left)) {
    circuit_->CancelTunnel(out->id);
    Object o = Fail("bridge", "bridged, but the hello did not come back");
    o.set("ms", ElapsedMs(began));
    return o;
  }
  const std::string tunnel = "t-" + std::to_string(next_tunnel_++);
  outbound_[tunnel] = out;
  Object o = Event("bridge");
  o.set("ok", true);
  o.set("tunnel", tunnel);
  o.set("ms", ElapsedMs(began));
  return o;
}

Object LabClient::BridgeEcho(const Object& command) {
  const auto it = outbound_.find(Text(command, "tunnel"));
  if (it == outbound_.end() || !it->second->session) {
    return Fail("bridge_echo", "no such bridge");
  }
  Outbound& out = *it->second;
  const int count = Int(command, "count", 10);
  const auto size = static_cast<size_t>(Int(command, "size", 1024));
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(Int(command, "timeout_ms", 10000));
  int sent = 0;
  int received = 0;
  int64_t max_rtt = 0;
  out.received.clear();
  for (int i = 0; i < count && std::chrono::steady_clock::now() < deadline && !out.closed; ++i) {
    const auto seq = static_cast<uint32_t>(i + 1);
    const auto at = std::chrono::steady_clock::now();
    if (!out.session->Send(EchoFrame(seq, size))) {
      break;
    }
    ++sent;
    const int left = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count());
    const bool back = Until(
        [&] {
          return std::any_of(out.received.begin(), out.received.end(), [&](const std::vector<uint8_t>& frame) {
            return EchoSeq(frame) == seq && frame.size() == std::max<size_t>(size, 4);
          });
        },
        std::max(left, 0));
    if (back) {
      ++received;
      max_rtt = std::max(max_rtt, ElapsedMs(at));
    }
  }
  Object o = Event("bridge_echo");
  o.set("ok", sent == count && received == count);
  o.set("sent", static_cast<int64_t>(sent));
  o.set("received", static_cast<int64_t>(received));
  o.set("max_rtt_ms", max_rtt);
  return o;
}

Object LabClient::BridgeClose(const Object& command) {
  const std::string tunnel = Text(command, "tunnel");
  if (const auto it = outbound_.find(tunnel); it != outbound_.end()) {
    circuit_->CancelTunnel(it->second->id);
    outbound_.erase(it);
  } else if (const auto in = inbound_.find(tunnel); in != inbound_.end()) {
    if (in->second->session) {
      in->second->session->Close();
    }
    inbound_.erase(in);
  } else {
    return Fail("bridge_close", "no such bridge");
  }
  Turn();
  Object o = Event("bridge_close");
  o.set("ok", true);
  return o;
}

Object LabClient::Bridges() {
  std::vector<Value> open;
  for (const auto& [tunnel, out] : outbound_) {
    if (out->closed || !circuit_->IsTunnelActive(out->id)) {
      continue;
    }
    Object row;
    row.set("tunnel", tunnel);
    row.set("peer", out->peer);
    row.set("inbound", false);
    open.emplace_back(pp::common::ObjectValue(row));
  }
  for (const auto& [tunnel, in] : inbound_) {
    if (in->closed || !in->session || in->session->IsClosed()) {
      continue;
    }
    Object row;
    row.set("tunnel", tunnel);
    row.set("peer", in->peer);
    row.set("inbound", true);
    open.emplace_back(pp::common::ObjectValue(row));
  }
  Object o = Event("bridges");
  o.set("ok", true);
  o.set("open", Object::array(std::move(open)));
  return o;
}

Object LabClient::Snapshot() {
  std::vector<Value> links;
  for (const auto& [peer, addrs] : endpoints_) {
    for (const auto& link : peer_->Runtime().LinksOfPeer(peer)) {
      Object row;
      row.set("peer", peer);
      row.set("kind", PathKindName(link.path_kind));
      row.set("last_rx_age_ms", link.last_rx_age_ms);
      links.emplace_back(pp::common::ObjectValue(row));
    }
  }
  Object channels;
  for (const auto& [protocol, count] : peer_->Runtime().CountOpenChannelsByProtocol()) {
    channels.set(protocol, static_cast<int64_t>(count));
  }
  Object o = Event("snapshot");
  o.set("ok", true);
  o.set("links", Object::array(std::move(links)));
  o.set("channels", channels);
  o.set("parked_relays", static_cast<int64_t>(circuit_->ParkedRelayCount()));
  return o;
}

// --- The relay protocol over Amp ----------------------------------------------------------------------------------

LabClient::CallAnswer LabClient::Call(const std::string& node, const std::string& op, const Object& body,
                                      const int timeout_ms) {
  CallAnswer answer;
  const auto began = std::chrono::steady_clock::now();
  const auto left = [&] { return std::max(0, timeout_ms - static_cast<int>(ElapsedMs(began))); };
  if (const auto failed = Associate(node, timeout_ms)) {
    answer.error = "associate: " + *failed;
    return answer;
  }
  pp::amp::ChannelPolicy policy = pp::amp::ControlJsonChannelPolicy();
  policy.read_once = false;
  pp::amp::AmpRuntime& runtime = peer_->Runtime();
  struct State {
    std::optional<uint32_t> channel;
    std::optional<bool> open;
    bool failed = false;
    std::vector<std::string> frames;
    bool closed = false;
  };
  auto state = std::make_shared<State>();
  runtime.OpenChannel(node, core::kRpcRelayProtocolId, policy, [state](const pp::amp::ChannelRoe& channel) {
    if (!channel) {
      state->failed = true;
      return;
    }
    state->channel = *channel;
  });
  if (!Until([&] { return state->channel.has_value() || state->failed; }, left()) || !state->channel) {
    answer.error = "the relay's channel did not open";
    return answer;
  }
  runtime.AwaitChannelOpen(node, *state->channel, std::chrono::milliseconds(left()),
                           [state](const pp::amp::ChannelOpenRoe& opened) { state->open = static_cast<bool>(opened); });
  if (!Until([&] { return state->open.has_value(); }, left()) || !state->open.value_or(false)) {
    answer.error = "the relay refused the channel";
    return answer;
  }
  auto session = runtime.BindChannel(
      node, *state->channel, policy,
      [state](Roe<std::vector<uint8_t>> frame) {
        if (!frame) {
          state->closed = true;
          return false;
        }
        state->frames.emplace_back(frame->begin(), frame->end());
        return true;
      },
      [state](const pp::amp::ChannelEnd&) { state->closed = true; });
  if (!session) {
    answer.error = "the relay's channel did not bind";
    return answer;
  }
  Object frame;
  frame.set("op", op);
  frame.set("body", body);
  (void)session->Send(Bytes(DumpJson(frame)));
  Until([&] { return !state->frames.empty() || state->closed; }, left());
  session->Close();
  if (state->frames.empty()) {
    answer.error = state->closed ? "the relay closed the call unanswered" : "no answer";
    return answer;
  }
  const auto parsed = TryParseObject(state->frames.front());
  if (!parsed) {
    answer.error = "the answer is not JSON";
    return answer;
  }
  answer.reached = true;
  answer.status = parsed->getIf<int64_t>("status").value_or(0);
  answer.code = Text(*parsed, "code");
  if (const Object* answered = parsed->getObject("body")) {
    answer.body = *answered;
  }
  return answer;
}

void LabClient::Sign(Object& body, const std::string& node, const int64_t timestamp,
                     const core::ByteVector& bytes) const {
  body.set("sign_version", int64_t{4});
  body.set("audience", node);
  body.set("timestamp", timestamp);
  body.set("signature", account_->SignTyped(bytes));
}

Object LabClient::Answer(const std::string& event, const CallAnswer& call) const {
  Object o = Event(event);
  if (!call.reached) {
    o.set("ok", false);
    o.set("error", call.error);
    return o;
  }
  o.set("ok", call.status == 200);
  o.set("status", call.status);
  if (!call.code.empty()) {
    o.set("code", call.code);
  }
  if (call.status != 200) {
    o.set("error", Text(call.body, "error"));
  }
  return o;
}

Object LabClient::RelayIdentity(const Object& command) {
  const std::string node = Text(command, "node");
  const CallAnswer call = Call(node, "relay_identity", Object{});
  Object o = Answer("relay_identity", call);
  if (call.status != 200) {
    return o;
  }
  // As an app checks it: the certificate verifies (version 2 read), names the relay id answered, serves Amp, and its
  // transport key is the PeerId this device dialled.
  const std::string relay_id = Text(call.body, "relay_id");
  const auto check = core::ReceiveRelayCertificateB64(Text(call.body, "certificate_b64"), core::RelayId{}, NowMs(),
                                                      core::kRelayCertificateVersion2);
  if (!check.accepted()) {
    o.set("ok", false);
    o.set("error",
          "certificate: " + std::string(core::RelayCertificateVerdictName(check.verdict)) + " " + check.detail);
    return o;
  }
  const core::RelayCertificate& certificate = *check.certificate;
  const bool amp = (certificate.body.Bindings() & core::kRelayBindingAmp) != 0;
  const bool certifies_peer = certificate.audience_peer_id == node;
  const bool same_relay = certificate.relay_id.ToString() == relay_id;
  o.set("ok", amp && certifies_peer && same_relay);
  o.set("relay_id", relay_id);
  o.set("owner", core::RelayCertificateOwner(certificate).value_or(""));
  o.set("amp", amp);
  o.set("certifies_peer", certifies_peer);
  if (!same_relay) {
    o.set("error", "the certificate is another relay's");
  }
  last_relay_id_ = relay_id;
  return o;
}

Object LabClient::Card(const Object& command) {
  std::vector<core::RelayId> owned;
  if (const Array* relays = command.getArray("owned_relays")) {
    for (const Value& each : relays->elements) {
      const auto text = pp::common::asString(each);
      const auto relay = text ? core::RelayId::Parse(*text) : std::nullopt;
      if (!relay) {
        return Fail("card", "owned_relays: not a relay id");
      }
      owned.push_back(*relay);
    }
  }
  pp::ExtArea ext;
  if (!owned.empty()) {
    auto with = core::WithOwnedRelays({}, owned);
    if (!with) {
      return Fail("card", with.error().message);
    }
    ext = std::move(*with);
  }
  const core::AccountRawSignFn sign = RawSigner(account_->signing.secret_key);
  auto keys = core::MakeKeyCard(account_->id, core::Base64Encode(account_->signing.public_key),
                                core::Base64Encode(account_->kem_public_key), sign);
  auto device_key = core::TypedSigningPublicKey(peer_->identity_public_key);
  if (!keys || !device_key) {
    return Fail("card", "the card's keys do not encode");
  }
  core::AccountCard card{.keys = std::move(*keys),
                         .nickname = "lab",
                         .devices = {core::AccountCardDevice{.peer_id = peer_->peer_id,
                                                             .signing_public_key_b64 = core::Base64Encode(*device_key),
                                                             .kem_public_key_b64 = account_->kem_public_key_b64}},
                         .issued_at = NowMs() - 60 * 1000,
                         .ext = std::move(ext)};
  auto signed_card = core::SignAccountCard(std::move(card), sign);
  if (!signed_card) {
    return Fail("card", signed_card.error().message);
  }
  card_ = core::AccountCardToJson(*signed_card);
  Object o = Event("card");
  o.set("ok", true);
  return o;
}

Object LabClient::Invite(const Object& command) {
  const std::string relay = command.getString("relay").value_or(last_relay_id_);
  const auto relay_id = core::RelayId::Parse(relay);
  if (!relay_id) {
    return Fail("invite", "no relay id (relay_identity first, or `relay`)");
  }
  const int64_t now = NowMs();
  core::RelayInvite invite{.relay_id = *relay_id,
                           .provider = account_->id,
                           .invitee_account_id = Text(command, "for"),
                           .issued_at = now,
                           .expires_at = now + 90 * kDayMs,
                           .ext = {},
                           .signature = {}};
  auto signed_invite = core::SignRelayInvite(invite, RawSigner(account_->signing.secret_key));
  if (!signed_invite) {
    return Fail("invite", signed_invite.error().message);
  }
  Object o = Event("invite");
  o.set("ok", true);
  o.set("invite", core::RelayInviteToJson(*signed_invite));
  return o;
}

Object LabClient::Grant(const Object& command) {
  auto grant = core::IssueRelayGrant(account_->id, Text(command, "to"), NowMs(),
                                     [this](const std::vector<uint8_t>& bytes) { return account_->SignBare(bytes); });
  if (!grant) {
    return Fail("grant", grant.error().message);
  }
  Object o = Event("grant");
  o.set("ok", true);
  o.set("grant", core::RelayGrantToJson(*grant));
  return o;
}

Object LabClient::RelayRegister(const Object& command) {
  const std::string node = Text(command, "node");
  Object start;
  start.set("public_key", account_->public_key_b64);
  start.set("kem_public_key_b64", account_->kem_public_key_b64);
  const CallAnswer started = Call(node, "register_start", start);
  if (started.status != 200) {
    return Answer("relay_register", started);
  }
  const std::string challenge = Text(started.body, "challenge");
  Object body;
  body.set("challenge", challenge);
  body.set("public_key", account_->public_key_b64);
  body.set("kem_public_key_b64", account_->kem_public_key_b64);
  if (const Object* invite = command.getObject("invite")) {
    body.set("invite", *invite);
  }
  if (const Object* receipt = command.getObject("receipt")) {
    body.set("receipt", *receipt);
  }
  if (card_) {
    body.set("account_card", *card_);
  }
  const int64_t now = NowMs();
  Sign(body, node, now,
       core::BuildRegistrationSignBytes(node, challenge, account_->public_key_b64, account_->kem_public_key_b64, now));
  const CallAnswer call = Call(node, "register", body);
  Object o = Answer("relay_register", call);
  if (call.status == 200) {
    if (const Object* receipt = call.body.getObject("receipt")) {
      o.set("receipt", *receipt);
    }
    if (const auto until = core::ParseIso8601UnixMs(Text(call.body, "expires_at"))) {
      o.set("until", *until);
    }
  }
  return o;
}

Object LabClient::OfferSet(const Object& command) {
  const std::string node = Text(command, "node");
  const auto relay_id = core::RelayId::Parse(command.getString("relay").value_or(last_relay_id_));
  if (!relay_id) {
    return Fail("offer_set", "no relay id (relay_identity first, or `relay`)");
  }
  core::RelayOffer offer;
  offer.provider = account_->id;
  offer.relay_id = *relay_id;
  offer.who = core::RelayOfferWho::Friends;
  offer.retention_days = 7;
  offer.max_records = 1000;
  offer.max_bytes = 16777216;
  offer.price_minor = command.getNonNegInt("price").value_or(0);
  offer.issued_at = NowMs();
  if (offer.price_minor > 0) {
    auto ext = core::WithRelayPayTo(offer.ext, core::RelayPayTo{.network_id = Text(command, "network"),
                                                                .account = command.getNonNegInt("pay_to").value_or(0)});
    if (!ext) {
      return Fail("offer_set", ext.error().message);
    }
    offer.ext = std::move(*ext);
  }
  auto signed_offer = core::SignRelayOffer(offer, RawSigner(account_->signing.secret_key));
  if (!signed_offer) {
    return Fail("offer_set", signed_offer.error().message);
  }
  return Answer("offer_set", Call(node, "offer-set", core::RelayOfferToJson(*signed_offer)));
}

Object LabClient::PayQuote(const Object& command) {
  const std::string node = Text(command, "node");
  const uint64_t periods = command.getNonNegInt("periods").value_or(0);
  Object body;
  body.set("public_key", account_->public_key_b64);
  body.set("periods", static_cast<int64_t>(periods));
  if (const Object* invite = command.getObject("invite")) {
    body.set("invite", *invite);
  }
  const int64_t now = NowMs();
  Sign(body, node, now, core::BuildRelayPayQuoteSignBytes(node, account_->public_key_b64, periods, now));
  const CallAnswer call = Call(node, "pay-quote", body);
  Object o = Answer("pay_quote", call);
  if (call.status == 200) {
    o.set("quote", call.body); // reference, amount, network, pay_to, status, paid_until: as the relay said
  }
  return o;
}

Object LabClient::ReceiptRenew(const Object& command) {
  const std::string node = Text(command, "node");
  Object body;
  body.set("account_id", account_->id);
  const int64_t now = NowMs();
  Sign(body, node, now, core::BuildRelayReceiptRenewSignBytes(node, account_->id, now));
  const CallAnswer call = Call(node, "receipt", body);
  Object o = Answer("receipt_renew", call);
  if (const Object* receipt = call.body.getObject("receipt"); receipt && call.status == 200) {
    o.set("receipt", *receipt);
  }
  return o;
}

Object LabClient::InviteRevoke(const Object& command) {
  const std::string node = Text(command, "node");
  const std::string invitee = Text(command, "account");
  const bool delete_mail = command.getIf<bool>("delete_mail").value_or(false);
  Object body;
  body.set("account_id", account_->id);
  body.set("invitee_account_id", invitee);
  body.set("delete_mail", int64_t{delete_mail ? 1 : 0});
  const int64_t now = NowMs();
  Sign(body, node, now, core::BuildRelayInviteRevokeSignBytes(node, account_->id, invitee, delete_mail, now));
  const CallAnswer call = Call(node, "invite-revoke", body);
  Object o = Answer("invite_revoke", call);
  if (const Object* revoke = call.body.getObject("receipt_revoke"); revoke && call.status == 200) {
    o.set("receipt_revoke", *revoke);
  }
  return o;
}

Object LabClient::Send(const Object& command) {
  const std::string node = Text(command, "node");
  const std::string to = Text(command, "to");
  const auto size = static_cast<size_t>(std::max(1, Int(command, "size", 256)));
  core::ByteVector blob(size);
  randombytes_buf(blob.data(), blob.size());
  const uint64_t index_key = next_index_key_++;
  Object body;
  body.set("sender_account_id", account_->id);
  body.set("recipient_account_id", to);
  body.set("stream_id", kLabStream);
  body.set("index_key", static_cast<int64_t>(index_key));
  body.set("blob_b64", core::Base64Encode(blob));
  body.set("sender_public_key_b64", account_->public_key_b64);
  if (const Object* grant = command.getObject("grant")) {
    body.set("grant", *grant);
  }
  const int64_t now = NowMs();
  Sign(body, node, now, core::BuildMailboxSendSignBytes(node, account_->id, to, kLabStream, index_key, now));
  return Answer("send", Call(node, "send", body));
}

Object LabClient::Poll(const Object& command) {
  const std::string node = Text(command, "node");
  const std::string cursor = Text(command, "cursor");
  Object body;
  body.set("requester_account_id", account_->id);
  body.set("cursor", cursor);
  const int64_t now = NowMs();
  Sign(body, node, now, core::BuildMailboxPollSignBytes(node, account_->id, cursor, now));
  const CallAnswer call = Call(node, "poll_inbox", body);
  Object o = Answer("poll", call);
  if (call.status != 200) {
    return o;
  }
  std::vector<Value> records;
  if (const Array* messages = call.body.getArray("messages")) {
    for (const Value& each : messages->elements) {
      const Object* message = pp::common::asObject(each);
      if (!message) {
        continue;
      }
      const auto blob = core::Base64Decode(Text(*message, "blob_b64"));
      Object record;
      record.set("sender", Text(*message, "sender_account_id"));
      record.set("size", static_cast<int64_t>(blob ? blob->size() : 0));
      record.set("index_key", message->getIf<int64_t>("index_key").value_or(0));
      records.emplace_back(pp::common::ObjectValue(record));
    }
  }
  o.set("records", Object::array(std::move(records)));
  o.set("cursor", Text(call.body, "next_cursor"));
  return o;
}

Object LabClient::Ack(const Object& command) {
  const std::string node = Text(command, "node");
  const std::string cursor = Text(command, "cursor");
  Object body;
  body.set("requester_account_id", account_->id);
  body.set("cursor", cursor);
  const int64_t now = NowMs();
  Sign(body, node, now, core::BuildMailboxAckSignBytes(node, account_->id, cursor, now));
  return Answer("ack", Call(node, "ack_inbox", body));
}

Object LabClient::StartWatch(const Object& command) {
  const std::string node = Text(command, "node");
  const int timeout_ms = Int(command, "timeout_ms", 15000);
  if (const auto failed = Associate(node, timeout_ms)) {
    return Fail("watch", "associate: " + *failed);
  }
  pp::amp::ChannelPolicy policy = pp::amp::ControlJsonChannelPolicy(std::chrono::milliseconds{0});
  policy.read_once = false;
  pp::amp::AmpRuntime& runtime = peer_->Runtime();
  auto channel = std::make_shared<std::optional<uint32_t>>();
  auto failed = std::make_shared<bool>(false);
  runtime.OpenChannel(node, core::kRpcRelayProtocolId, policy, [channel, failed](const pp::amp::ChannelRoe& opened) {
    if (opened) {
      *channel = *opened;
    } else {
      *failed = true;
    }
  });
  if (!Until([&] { return channel->has_value() || *failed; }, timeout_ms) || !*channel) {
    return Fail("watch", "the relay's channel did not open");
  }
  auto open = std::make_shared<std::optional<bool>>();
  runtime.AwaitChannelOpen(node, **channel, std::chrono::milliseconds(timeout_ms),
                           [open](const pp::amp::ChannelOpenRoe& opened) { *open = static_cast<bool>(opened); });
  if (!Until([&] { return open->has_value(); }, timeout_ms) || !open->value_or(false)) {
    return Fail("watch", "the relay refused the channel");
  }
  auto watch = std::make_shared<Watch>();
  watch->node = node;
  std::weak_ptr<Watch> weak = watch;
  watch->session = runtime.BindChannel(
      node, **channel, policy,
      [weak](Roe<std::vector<uint8_t>> frame) {
        const auto held = weak.lock();
        if (!held) {
          return false;
        }
        if (!frame) {
          held->closed = true;
          return false;
        }
        held->frames.emplace_back(frame->begin(), frame->end());
        return true;
      },
      [weak](const pp::amp::ChannelEnd&) {
        if (const auto held = weak.lock()) {
          held->closed = true;
        }
      });
  if (!watch->session) {
    return Fail("watch", "the relay's channel did not bind");
  }
  Object body;
  body.set("requester_account_id", account_->id);
  body.set("cursor", "");
  const int64_t now = NowMs();
  Sign(body, node, now, core::BuildMailboxPollSignBytes(node, account_->id, "", now));
  Object frame;
  frame.set("op", "watch");
  frame.set("body", body);
  (void)watch->session->Send(Bytes(DumpJson(frame)));
  // A held call answers nothing while it holds (AMP.md § watch): a refusal or a close in the first second says it
  // was not taken.
  const auto began = std::chrono::steady_clock::now();
  Until([&] { return !watch->frames.empty() || watch->closed; }, 1000);
  for (const std::string& text : watch->frames) {
    const auto parsed = TryParseObject(text);
    if (parsed && parsed->getIf<int64_t>("status")) {
      CallAnswer refused;
      refused.reached = true;
      refused.status = *parsed->getIf<int64_t>("status");
      refused.code = Text(*parsed, "code");
      if (const Object* answered = parsed->getObject("body")) {
        refused.body = *answered;
      }
      watch->session->Close();
      return Answer("watch", refused);
    }
  }
  if (watch->closed) {
    return Fail("watch", "the relay closed the watch");
  }
  watches_.push_back(watch);
  Object o = Event("watch");
  o.set("ok", true);
  o.set("ms", ElapsedMs(began));
  return o;
}

// --- The media relay's seat ---------------------------------------------------------------------------------------

std::variant<mesh::MediaRelayQuote, Object> LabClient::QuoteFrom(const std::string& event, const std::string& node,
                                                                 const std::string& session, const Object& command) {
  mesh::MediaRelayQuoteRequest request;
  request.session_id = session;
  request.participants = Int(command, "participants", 3);
  request.data = command.getIf<bool>("data").value_or(false);
#if PP_NODE_LAB_PUBLISHERS
  request.publishers = command.getIf<bool>("publishers").value_or(true); // offered, as an app at this mesh offers it
#endif
  if (command.getIf<bool>("receive_only").value_or(false)) {
    request.video_levels.clear(); // a viewer offers no level to publish
  }
  const int timeout_ms = Int(command, "timeout_ms", 8000);
  tools::AsyncWait<mesh::MediaRelayQuote> wait;
  // A quote refused at its start (no address or link for the hop, the service not started) still answers through
  // `wait`, posted to the io lane: wait for that answer either way, since `wait` lives on this frame.
  (void)media_->StartQuote(node, request, wait.Fn(), timeout_ms);
  if (!Until([&] { return wait.done.load(); }, timeout_ms + 2000)) {
    Object o = Fail(event, "quote: no answer");
    o.set("code", "timeout"); // this client's own wait, past the quote's
    return o;
  }
  if (!wait.result) {
    Object o = Fail(event, "quote: " + wait.result.error().message);
    o.set("code", MediaErrName(wait.result.error().GetCode()));
    return o;
  }
  if (!wait.result->ok) {
    Object o = Fail(event, "quote: " + wait.result->error);
    o.set("code", "refused");
    return o;
  }
  return *wait.result;
}

Object LabClient::MediaQuote(const Object& command) {
  const std::string node = Text(command, "node");
  if (node.empty()) {
    return Fail("media_quote", "node is needed");
  }
  std::string session = Text(command, "session");
  if (session.empty()) {
    session = "lab-" + peer_->peer_id.substr(peer_->peer_id.size() > 8 ? peer_->peer_id.size() - 8 : 0);
  }
  const auto began = std::chrono::steady_clock::now();
  auto quote = QuoteFrom("media_quote", node, session, command);
  if (auto* refused = std::get_if<Object>(&quote)) {
    refused->set("ms", ElapsedMs(began));
    return *refused;
  }
  const auto& q = std::get<mesh::MediaRelayQuote>(quote);
  std::vector<Value> levels;
  for (const uint8_t level : q.video_levels) {
    levels.emplace_back(static_cast<int64_t>(level));
  }
  Object o = Event("media_quote");
  o.set("ok", true);
  o.set("session", session);
  o.set("quote", q.quote_id);
  o.set("data", q.data);
  o.set("video_levels", Object::array(std::move(levels)));
#if PP_NODE_LAB_PUBLISHERS
  o.set("publishers", q.publishers); // the relay tells this seat who publishes (a relay before v13.5 never says so)
#endif
  o.set("mode", q.pricing_mode);
  o.set("ms", ElapsedMs(began));
  return o;
}

Object LabClient::MediaAttach(const Object& command) {
  const std::string node = Text(command, "node");
  const std::string session = Text(command, "session");
  if (node.empty() || session.empty()) {
    return Fail("media_attach", "node and session are needed");
  }
  const int timeout_ms = Int(command, "timeout_ms", 8000);
  const auto began = std::chrono::steady_clock::now();
  // A device quotes before it takes its seat, as an app does; `quote` takes one asked for already.
  std::string quote_id = Text(command, "quote");
  std::optional<mesh::MediaRelayQuote> quoted;
  if (quote_id.empty()) {
    auto quote = QuoteFrom("media_attach", node, session, command);
    if (auto* refused = std::get_if<Object>(&quote)) {
      refused->set("ms", ElapsedMs(began));
      return *refused;
    }
    quoted = std::get<mesh::MediaRelayQuote>(quote);
    quote_id = quoted->quote_id;
  }
  {
    const std::lock_guard<std::mutex> lock(seat_->mu);
    seat_->node = node;
    seat_->session = session;
    seat_->receive_only = command.getIf<bool>("receive_only").value_or(false);
    seat_->attached_at = std::chrono::steady_clock::now();
    for (auto& [stream, rx] : seat_->rx) {
      rx.heard_ms = -1;
    }
    // A session's end forgets who publishes; the new seat is told the full set at its attach.
    seat_->publishers.clear();
  }
  seat_->stream.store(static_cast<uint32_t>(Int(command, "stream", 0)));
  tools::AsyncWait<mesh::MediaRelayAttachResult> wait;
  // The relay's auth stub takes the session id (MediaRelayAuthStubOk).
  // As the quote: an attach refused at its start still answers through `wait`, which lives on this frame.
  (void)media_->StartAttach(
      node, quote_id, session, session,
      [weak = std::weak_ptr<Media>(seat_)](mesh::MediaDataFrame frame) {
        if (const auto seat = weak.lock()) {
          seat->Heard(frame);
        }
      },
      wait.Fn(), timeout_ms);
  if (!Until([&] { return wait.done.load(); }, timeout_ms + 2000) || !wait.result || !wait.result->ok) {
    Object o = Fail("media_attach", !wait.done.load() ? std::string("attach: no answer")
                                    : !wait.result    ? "attach: " + wait.result.error().message
                                                      : "attach: " + wait.result->error);
    o.set("code", !wait.done.load() ? "timeout"
                  : !wait.result    ? MediaErrName(wait.result.error().GetCode())
                                    : "refused");
    o.set("ms", ElapsedMs(began));
    return o;
  }
  {
    // A frame the seat it replaced took in while this one attached is not this seat's.
    const std::lock_guard<std::mutex> lock(seat_->mu);
    for (auto& [stream, rx] : seat_->rx) {
      rx.heard_ms = -1;
    }
  }
  media_->StartClientFrameReader();
  if (const Array* streams = command.getArray("subscribe")) {
    for (const Value& each : streams->elements) {
      if (const auto stream = pp::common::asNonNegInt(each)) {
        (void)media_->Subscribe(static_cast<uint32_t>(*stream), kMediaChannel);
      }
    }
  }
  {
    const std::lock_guard<std::mutex> lock(seat_->mu);
    seat_->ended.clear();
  }
  Object o = Event("media_attach");
  o.set("ok", true);
  o.set("seat", wait.result->session_token);
  o.set("quote", quote_id);
#if PP_NODE_LAB_PUBLISHERS
  if (quoted) {
    o.set("publishers", quoted->publishers);
  }
#endif
  o.set("ms", ElapsedMs(began));
  return o;
}

Object LabClient::MediaSubscribe(const Object& command) {
  const Array* streams = command.getArray("streams");
  if (!streams) {
    return Fail("media_subscribe", "streams are needed");
  }
  for (const Value& each : streams->elements) {
    const auto stream = pp::common::asNonNegInt(each);
    if (!stream) {
      return Fail("media_subscribe", "a stream is a number");
    }
    if (auto subscribed = media_->Subscribe(static_cast<uint32_t>(*stream), kMediaChannel); !subscribed) {
      Object o = Fail("media_subscribe", subscribed.error().message);
      o.set("code", MediaErrName(subscribed.error().GetCode()));
      return o;
    }
  }
  Object o = Event("media_subscribe");
  o.set("ok", true);
  return o;
}

Object LabClient::MediaSend(const Object& command) {
  if (!media_->IsAttached()) {
    return Fail("media_send", "not attached");
  }
  if (const std::lock_guard<std::mutex> lock(seat_->mu); seat_->receive_only) {
    return Fail("media_send", "a receive-only seat sends nothing");
  }
  StopSending();
  const auto interval = std::chrono::milliseconds(std::max(1, Int(command, "interval_ms", 20)));
  const auto size = static_cast<size_t>(std::max(1, Int(command, "size", kMediaFrameBytes)));
  seat_->stop.store(false);
  // A capture thread of its own, as a call's engine sends: SendFrame posts to the io lane, never waiting for it.
  seat_->sender = std::thread([media = media_.get(), seat = seat_, interval, size] {
    uint64_t instance = 0;
    randombytes_buf(&instance, sizeof(instance));
    instance |= 1; // 0 only on frames that are not sealed; the relay never opens them either way
    const auto began = std::chrono::steady_clock::now();
    auto next = began;
    while (!seat->stop.load()) {
      mesh::MediaDataFrame frame;
      frame.stream_id = seat->stream.load();
      frame.channel_id = kMediaChannel;
      frame.channel_type = mesh::MediaChannelTypeFor(kMediaChannel);
      frame.seq = ++seat->seq;
      frame.capture_ts = static_cast<uint32_t>(ElapsedMs(began));
      frame.instance = instance;
      frame.payload.assign(size, 0x5a);
      if (media->SendFrame(frame)) {
        ++seat->sent;
      }
      next += interval;
      std::this_thread::sleep_until(next);
    }
  });
  Object o = Event("media_send");
  o.set("ok", true);
  return o;
}

int64_t LabClient::StopSending() {
  if (seat_ && seat_->sender.joinable()) {
    seat_->stop.store(true);
    seat_->sender.join();
  }
  return seat_ ? seat_->sent.load() : 0;
}

Object LabClient::MediaStop() {
  Object o = Event("media_stop");
  o.set("ok", true);
  o.set("sent", StopSending());
  return o;
}

Object LabClient::MediaStats() {
  const mesh::MediaRelayClientHealth health = media_->HealthSnapshot();
  Object o = Event("media_stats");
  o.set("ok", true);
  o.set("attached", media_->IsAttached());
  o.set("data_lane", health.data_lane);
  o.set("lane_wait_drops", static_cast<int64_t>(health.lane_wait_drops));
  const int64_t sent = seat_->sent.load();
  Object rx;
  {
    const std::lock_guard<std::mutex> lock(seat_->mu);
    o.set("session", seat_->session);
    o.set("stream", static_cast<int64_t>(seat_->stream.load()));
    o.set("ended", seat_->ended);
    o.set("tx", sent - seat_->sent_reported);
    seat_->sent_reported = sent;
#if PP_NODE_LAB_PUBLISHERS
    std::vector<Value> publishers;
    for (const uint32_t stream : seat_->publishers) {
      publishers.emplace_back(static_cast<int64_t>(stream));
    }
    o.set("publishers", Object::array(std::move(publishers)));
    std::vector<Value> events;
    for (const Media::PublisherEvent& event : seat_->publisher_events) {
      Object row;
      row.set("stream", static_cast<int64_t>(event.stream));
      row.set("joined", event.joined);
      row.set("ms", event.ms);
      events.emplace_back(pp::common::ObjectValue(row));
    }
    o.set("publisher_events", Object::array(std::move(events)));
#endif
    seat_->publisher_events.clear();
    for (auto& [stream, r] : seat_->rx) {
      Object row;
      row.set("frames", r.frames);
      row.set("max_gap_ms", r.max_gap_ms);
      row.set("lost", r.lost);
      row.set("heard_ms", r.heard_ms);
      rx.set(std::to_string(stream), row);
      r.frames = 0;
      r.max_gap_ms = 0;
      r.lost = 0;
    }
  }
  o.set("rx", rx);
  return o;
}

Object LabClient::MediaDetach() {
  StopSending();
  media_->Detach();
  {
    const std::lock_guard<std::mutex> lock(seat_->mu);
    seat_->publishers.clear();
  }
  Turn();
  Object o = Event("media_detach");
  o.set("ok", true);
  return o;
}

} // namespace pp::node::lab
