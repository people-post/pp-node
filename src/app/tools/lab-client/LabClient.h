#pragma once

// pp-node-lab-client's device (tools/lab/README.md; projects/node-lab NL002, NL006): an Amp stack on a real UDP socket,
// the mesh's circuit and media relay clients, and the relay protocol's calls over Amp signed under one account. It runs
// one command at a time, pumping its stack while it waits, and answers each with one JSON line; what happens between
// commands (a watch's mail, a bridge opened to it, a seat's frames) it says as an event line of its own or counts.

#include "tools/common/AmpPeer.h"
#include "tools/lab-client/LabStore.h"

#include "core/crypto/CryptoTypes.h"
#include "core/crypto/MlDsa.h"
#include "mesh/l4/circuit/client/CircuitClientCoordinator.h"
#include "mesh/l4/media_relay/client/MediaRelayClientCoordinator.h"

#include "common/Value.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace pp::node::lab {

using ::pp::common::Object;

/** The echo protocol a bridge to this device is answered on: every frame back as it came. */
inline constexpr char kLabEchoProtocol[] = "/test/node-lab-echo/1.0.0";

/** The account a device acts for: its keys from a seed, as the relay role's tests make them. */
struct LabAccount {
  core::MlDsaKeyPair signing;
  core::ByteVector kem_public_key;
  /** Typed, standard base64. */
  std::string public_key_b64;
  std::string kem_public_key_b64;
  std::string id;

  /** From a 32-byte seed: the signing key from it, the KEM key from it twice over. */
  static Roe<LabAccount> FromSeed(const core::ByteVector& seed);
  /** A typed signature over `bytes`, standard base64 (a signed call's `signature`). */
  std::string SignTyped(const core::ByteVector& bytes) const;
  /** A bare ML-DSA-65 signature over `bytes`, standard base64 (records that type it themselves). */
  Roe<std::string> SignBare(const core::ByteVector& bytes) const;
};

class LabClient {
public:
  struct Options {
    uint16_t port = 4001;
    std::vector<std::string> seeds;
    core::ByteVector account_seed; // empty: a random account
    /** The socket's receive buffer; 0: the OS default, as an app's mesh binds a device that serves no one. */
    size_t udp_receive_buffer_bytes = 0;
  };
  using Emit = std::function<void(const Object& line)>;

  LabClient(Options options, Emit emit);
  ~LabClient();
  LabClient(const LabClient&) = delete;
  LabClient& operator=(const LabClient&) = delete;

  /** Starts the stack; the ready line (or why it did not start). */
  Object Start();
  /** One command line; its answer. `quit` sets Quit(). */
  Object Handle(const Object& command);
  /** One turn of the stack, and the events it raised. */
  void Turn();
  bool Quit() const { return quit_; }
  void Stop();

private:
  struct Outbound;
  struct Inbound;
  struct Watch;
  struct Media;
  struct CallAnswer {
    bool reached = false; // the relay answered at all
    std::string error;    // why not
    int64_t status = 0;
    std::string code;
    Object body;
  };

  /** Pumps until `done()` or `timeout_ms`, flushing events: whether it was done. */
  bool Until(const std::function<bool()>& done, int timeout_ms);
  /** Associates with `peer` (an address it was given), within `timeout_ms`; why not. */
  std::optional<std::string> Associate(const std::string& peer, int timeout_ms);
  /** One relay call over Amp (one channel, one request, one answer: pp-specs contracts/relay/AMP.md). */
  CallAnswer Call(const std::string& node, const std::string& op, const Object& body, int timeout_ms = 15000);
  /** Adds the signed call's envelope: `sign_version` 4, the node as audience, now, the signature over `bytes(…)`. */
  void Sign(Object& body, const std::string& node, int64_t timestamp, const core::ByteVector& bytes) const;
  Object Answer(const std::string& event, const CallAnswer& call) const;

  Object Endpoint(const Object& command);
  Object Dial(const Object& command);
  Object Park(const Object& command);
  Object Bridge(const Object& command);
  Object BridgeEcho(const Object& command);
  Object BridgeClose(const Object& command);
  Object Bridges();
  Object Snapshot();
  Object RelayIdentity(const Object& command);
  Object Card(const Object& command);
  Object Invite(const Object& command);
  Object Grant(const Object& command);
  Object RelayRegister(const Object& command);
  /** `offer_set`: this account, as the relay's owner, signs an offer to friends and gives it (projects/relay-payment). */
  Object OfferSet(const Object& command);
  /** `pay_quote`: this account asks for a quote of `periods` (0: its status), with an `invite` when not registered. */
  Object PayQuote(const Object& command);
  Object ReceiptRenew(const Object& command);
  Object InviteRevoke(const Object& command);
  Object Send(const Object& command);
  Object Poll(const Object& command);
  Object Ack(const Object& command);
  Object StartWatch(const Object& command);
  Object MediaQuote(const Object& command);
  Object MediaAttach(const Object& command);
  Object MediaSubscribe(const Object& command);
  Object MediaSend(const Object& command);
  Object MediaStop();
  Object MediaStats();
  Object MediaDetach();

  /** A quote from `node` for `session`: the quote, or the answer that says why not. */
  std::variant<mesh::MediaRelayQuote, Object> QuoteFrom(const std::string& event, const std::string& node,
                                                        const std::string& session, const Object& command);
  /** Stops the frame thread, if one runs: the frames it sent. */
  int64_t StopSending();

  void ServeEcho();

  Options options_;
  Emit emit_;
  bool quit_ = false;
  std::unique_ptr<tools::AmpPeer> peer_;
  std::unique_ptr<mesh::CircuitClientCoordinator> circuit_;
  std::unique_ptr<mesh::MediaRelayClientCoordinator> media_;
  /** The store's calls and bytes, and carriers (LabStore). */
  std::unique_ptr<LabStore> store_;
  /** This device's seat on a node's media relay (one at a time, as a device holds one), and what it heard. */
  std::shared_ptr<Media> seat_;
  std::optional<LabAccount> account_;
  /** The addresses given per PeerId (`endpoint`, `--seed`): every one is registered. */
  std::map<std::string, std::vector<std::string>> endpoints_;
  std::map<std::string, std::shared_ptr<Outbound>> outbound_;
  std::map<std::string, std::shared_ptr<Inbound>> inbound_;
  std::vector<std::shared_ptr<Watch>> watches_;
  /** Nodes this device is parked on, and when it renews its reservation there next (as the mesh's rendezvous does). */
  std::map<std::string, std::chrono::steady_clock::time_point> parks_;
  /** Events raised inside a pump (a watch's frames), said after it. */
  std::vector<Object> pending_events_;
  int next_tunnel_ = 1;
  uint64_t next_index_key_ = 1;
  /** This account's card, to register with (`card`). */
  std::optional<Object> card_;
  /** The relay the last `relay_identity` read: what an invite names. */
  std::string last_relay_id_;
};

} // namespace pp::node::lab
