#include "tools/lab-client/LabStore.h"

#include "tools/lab-client/LabClient.h"

#include "amp/L3/ChannelPolicy.h"
#include "amp/link/Types.h"
#include "core/crypto/blob/BlobId.h"
#include "core/net/RelayAudience.h"
#include "core/net/RelayStore.h"
#include "core/net/RelayStoreTransfer.h"
#include "core/net/RelayTransport.h"
#include "core/types/ProtocolIds.h"

#include "common/ValueJson.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace pp::node::lab {
namespace {

using ::pp::common::DumpJson;
using ::pp::common::TryParseObject;
using namespace std::chrono_literals;

/** How long a relay call or a channel's open waits, as core's clients wait for an answer. */
constexpr auto kOpenWait = 10s;
constexpr auto kAnswerWait = 15s;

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

int64_t Int(const Object& o, const char* key, const int64_t fallback) {
  return o.getIf<int64_t>(key).value_or(fallback);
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

/** The lab's blob of `size` bytes: byte k is k mod 251 plus `salt` (pp-specs' store vectors' rule when salt is 0). */
std::vector<uint8_t> BlobBytes(const uint64_t size, const uint8_t salt) {
  std::vector<uint8_t> bytes(size);
  for (uint64_t k = 0; k < size; ++k) {
    bytes[k] = static_cast<uint8_t>(k % 251 + salt);
  }
  return bytes;
}

core::BlobTree TreeOf(const std::vector<uint8_t>& bytes) {
  core::BlobIdBuilder builder;
  builder.Update(bytes);
  return builder.Finish();
}

/** The contract's name for a store outcome's code (STORE.md § Refusals); this client's own two in its own words. */
const char* CodeName(const core::StoreCode code) {
  switch (code) {
    case core::StoreCode::kOk:
      return "";
    case core::StoreCode::kStoreUnavailable:
      return "store_unavailable";
    case core::StoreCode::kBlobNotFound:
      return "blob_not_found";
    case core::StoreCode::kBlobTooLarge:
      return "blob_too_large";
    case core::StoreCode::kQuotaExceeded:
      return "quota_exceeded";
    case core::StoreCode::kPendingLimit:
      return "pending_limit";
    case core::StoreCode::kReadOnly:
      return "read_only";
    case core::StoreCode::kNotOffered:
      return "not_offered";
    case core::StoreCode::kBadChunk:
      return "bad_chunk";
    case core::StoreCode::kBlobDamaged:
      return "blob_damaged";
    case core::StoreCode::kReadLimit:
      return "read_limit";
    case core::StoreCode::kBlobWithheld:
      return "blob_withheld";
    case core::StoreCode::kRelayUpgradeRequired:
      return "relay_upgrade_required";
    case core::StoreCode::kInvalidRequest:
      return "invalid_request";
    case core::StoreCode::kWrongLength:
      return "wrong_length";
    case core::StoreCode::kNewerId:
      return "newer_id";
  }
  return "unknown";
}

/** `ok`, and `code` and `reason` when the node refused. */
void SetOutcome(Object& o, const core::StoreOutcome& outcome) {
  o.set("ok", outcome.ok());
  if (!outcome.ok()) {
    o.set("code", std::string(CodeName(outcome.code)));
  }
  if (outcome.reason != core::StoreUnavailableReason::kNone) {
    o.set("reason", std::string(core::StoreUnavailableReasonName(outcome.reason)));
  }
  if (outcome.retry_at != 0) {
    o.set("retry_at", outcome.retry_at);
  }
}

/**
 * A channel on one of this device's ports, for a client thread: messages arrive on the stack's lane (pumped by the
 * main thread) and wait here; sends are posted to that lane. Its state is shared with the handlers, which may outlive
 * it.
 */
class ThreadChannel : public core::IStoreChannel {
public:
  explicit ThreadChannel(pp::amp::AmpRuntime& runtime) : runtime_(runtime), state_(std::make_shared<State>()) {}
  ~ThreadChannel() override { Close(); }

  /** Opens it on `port` to `peer`; false when it did not open (Why()). */
  bool Open(const std::shared_ptr<pp::amp::ProtocolPort>& port, const std::string& peer) {
    pp::amp::PortHandlers handlers;
    const std::weak_ptr<State> weak = state_;
    handlers.on_frame = [weak](Roe<std::vector<uint8_t>> body) {
      if (auto state = weak.lock(); state && body) {
        const std::lock_guard<std::mutex> lock(state->mu);
        state->inbox.push_back(std::move(*body));
        state->cv.notify_all();
      }
      return true;
    };
    handlers.on_closed = [weak](const pp::amp::ChannelEnd&) {
      if (auto state = weak.lock()) {
        const std::lock_guard<std::mutex> lock(state->mu);
        state->closed = true;
        state->cv.notify_all();
      }
    };
    runtime_.PostToIo([weak, port, peer, handlers = std::move(handlers)]() mutable {
      port->Open(peer, std::chrono::duration_cast<std::chrono::milliseconds>(kOpenWait), std::move(handlers),
                 [weak](pp::amp::PortOpenRoe opened) {
                   auto state = weak.lock();
                   if (!state) {
                     if (opened && opened->session) {
                       opened->session->Close();
                     }
                     return;
                   }
                   const std::lock_guard<std::mutex> lock(state->mu);
                   if (opened) {
                     state->session = opened->session;
                   } else {
                     state->closed = true;
                     state->why = opened.error().message;
                   }
                   state->answered = true;
                   state->cv.notify_all();
                 });
    });
    std::unique_lock<std::mutex> lock(state_->mu);
    state_->cv.wait_for(lock, kOpenWait + 5s, [&] { return state_->answered; });
    if (!state_->answered) {
      state_->why = "no answer to the open";
    }
    return state_->session != nullptr && !state_->closed;
  }

  std::string Why() const {
    const std::lock_guard<std::mutex> lock(state_->mu);
    return state_->why;
  }

  Roe<void> Send(const std::span<const uint8_t> message) override {
    std::shared_ptr<pp::amp::ChannelSession> session;
    {
      const std::lock_guard<std::mutex> lock(state_->mu);
      if (state_->closed || !state_->session) {
        return Error("the channel is closed");
      }
      session = state_->session;
    }
    runtime_.PostToIo([session, bytes = std::vector<uint8_t>(message.begin(), message.end())]() mutable {
      (void)session->Send(std::move(bytes));
    });
    return {};
  }

  Roe<std::vector<uint8_t>> Receive(const std::chrono::milliseconds timeout) override {
    std::unique_lock<std::mutex> lock(state_->mu);
    if (!state_->cv.wait_for(lock, timeout, [&] { return !state_->inbox.empty() || state_->closed; })) {
      return Error("timed out");
    }
    if (state_->inbox.empty()) {
      return Error("the channel closed");
    }
    std::vector<uint8_t> message = std::move(state_->inbox.front());
    state_->inbox.pop_front();
    return message;
  }

  void Close() override {
    std::shared_ptr<pp::amp::ChannelSession> session;
    {
      const std::lock_guard<std::mutex> lock(state_->mu);
      session = std::move(state_->session);
    }
    if (session) {
      runtime_.PostToIo([session] { session->Close(); });
    }
  }

private:
  struct State {
    std::mutex mu;
    std::condition_variable cv;
    std::shared_ptr<pp::amp::ChannelSession> session;
    std::deque<std::vector<uint8_t>> inbox;
    bool answered = false;
    bool closed = false;
    std::string why;
  };
  pp::amp::AmpRuntime& runtime_;
  std::shared_ptr<State> state_;
};

class StoreOpener : public core::IStoreChannelOpener {
public:
  StoreOpener(pp::amp::AmpRuntime& runtime, std::shared_ptr<pp::amp::ProtocolPort> port, std::string node)
      : runtime_(runtime), port_(std::move(port)), node_(std::move(node)) {}
  Roe<core::StoreChannelOpened> Open() override {
    auto channel = std::make_unique<ThreadChannel>(runtime_);
    if (!channel->Open(port_, node_)) {
      return Error("the store's channel did not open: " + channel->Why());
    }
    return core::StoreChannelOpened{.channel = std::move(channel)};
  }

private:
  pp::amp::AmpRuntime& runtime_;
  std::shared_ptr<pp::amp::ProtocolPort> port_;
  std::string node_;
};

/** The relay protocol over Amp (pp-specs contracts/relay/AMP.md): one channel, one call, one answer frame. */
class AmpRelayTransport : public core::IRelayTransport {
public:
  AmpRelayTransport(pp::amp::AmpRuntime& runtime, std::shared_ptr<pp::amp::ProtocolPort> port, std::string node)
      : runtime_(runtime), port_(std::move(port)), node_(std::move(node)) {}
  Roe<core::RelayAnswer> Call(const std::string_view op, const Object& body) override {
    ThreadChannel channel(runtime_);
    if (!channel.Open(port_, node_)) {
      return Error("the relay's channel did not open: " + channel.Why());
    }
    Object frame;
    frame.set("op", std::string(op));
    frame.set("body", body);
    const std::string text = DumpJson(frame);
    if (auto sent = channel.Send(std::vector<uint8_t>(text.begin(), text.end())); !sent) {
      return sent.error();
    }
    auto answered = channel.Receive(std::chrono::duration_cast<std::chrono::milliseconds>(kAnswerWait));
    if (!answered) {
      return Error("no answer: " + answered.error().message);
    }
    const auto parsed = TryParseObject(std::string(answered->begin(), answered->end()));
    if (!parsed) {
      return Error("the answer is not JSON");
    }
    core::RelayAnswer answer;
    answer.status = static_cast<long>(parsed->getIf<int64_t>("status").value_or(0));
    // The HTTPS binding's body carries the refusal's code; the Amp frame beside it (AMP.md § Frames).
    Object answer_body = parsed->getObject("body") ? *parsed->getObject("body") : Object();
    if (const auto code = parsed->getString("code"); code && !code->empty() && !answer_body.contains("code")) {
      answer_body.set("code", *code);
    }
    answer.body = DumpJson(answer_body);
    return answer;
  }

private:
  pp::amp::AmpRuntime& runtime_;
  std::shared_ptr<pp::amp::ProtocolPort> port_;
  std::string node_;
};

class MemorySource : public core::IStoreChunkSource {
public:
  explicit MemorySource(const std::vector<uint8_t>& bytes) : bytes_(bytes) {}
  Roe<std::vector<uint8_t>> ReadChunk(const uint64_t index, uint64_t) override {
    const uint64_t from = index * core::kBlobChunkBytes;
    const uint64_t size = core::BlobChunkSize(bytes_.size(), index);
    return std::vector<uint8_t>(bytes_.begin() + static_cast<std::ptrdiff_t>(from),
                                bytes_.begin() + static_cast<std::ptrdiff_t>(from + size));
  }

private:
  const std::vector<uint8_t>& bytes_;
};

class MemorySink : public core::IStoreChunkSink {
public:
  Roe<void> Prepare(const uint64_t byte_length) override {
    bytes.resize(byte_length);
    return {};
  }
  Roe<void> WriteChunk(const uint64_t index, const std::span<const uint8_t> chunk) override {
    std::copy(chunk.begin(), chunk.end(), bytes.begin() + static_cast<std::ptrdiff_t>(index * core::kBlobChunkBytes));
    return {};
  }
  std::vector<uint8_t> bytes;
};

const char* PathKindName(const pp::amp::LinkPathKind kind) {
  switch (kind) {
    case pp::amp::LinkPathKind::Direct:
      return "direct";
    case pp::amp::LinkPathKind::Punched:
      return "punched";
    case pp::amp::LinkPathKind::Carrier:
      return "carrier";
  }
  return "unknown";
}

} // namespace

LabStore::LabStore(Deps deps) : deps_(std::move(deps)) {}

LabStore::~LabStore() {
  Stop();
}

bool LabStore::Handles(const std::string& cmd) {
  return cmd == "store_hold" || cmd == "store_put" || cmd == "store_get" || cmd == "store_list" || cmd == "carrier";
}

Object LabStore::Handle(const Object& command) {
  const std::string name = Text(command, "cmd");
  if (name == "carrier") {
    return Carrier(command);
  }
  if (Text(command, "node").empty()) {
    return Fail(name, "node is needed");
  }
  if (name == "store_hold") {
    return Hold(command);
  }
  if (name == "store_put") {
    return Put(command);
  }
  if (name == "store_get") {
    return Get(command);
  }
  return List(command);
}

void LabStore::Stop() {
  for (auto& [node, bridge] : carriers_) {
    if (bridge.session) {
      bridge.session->CloseQuiet();
    }
    if (deps_.circuit) {
      deps_.circuit->CancelTunnel(bridge.id);
    }
  }
  carriers_.clear();
}

void LabStore::Blocking(const std::function<void()>& work) {
  std::atomic<bool> done{false};
  std::thread thread([&] {
    work();
    done = true;
  });
  // Core's clients bound every wait of their own, so this ends; pumped until then, whatever it takes. Pumped without
  // the commands' 1 ms pause: a node sends a get's chunks as fast as the link takes them, as an app's mesh, whose io
  // lane never sleeps, reads them.
  while (!done.load()) {
    deps_.turn();
    std::this_thread::sleep_for(std::chrono::microseconds(50));
  }
  thread.join();
}

std::shared_ptr<pp::amp::ProtocolPort> LabStore::RelayPort() {
  if (!relay_port_) {
    pp::amp::ChannelPolicy policy = pp::amp::ControlJsonChannelPolicy();
    policy.read_once = false;
    relay_port_ = deps_.runtime->Port(std::string(core::kRpcRelayProtocolId), policy);
  }
  return relay_port_;
}

std::shared_ptr<pp::amp::ProtocolPort> LabStore::StorePort() {
  if (!store_port_) {
    // The node's policy for the store's channels (StoreEndpoint::Policy): Bulk, several messages, a wait for each.
    pp::amp::ChannelPolicy policy = pp::amp::MakeBulkChannelPolicy();
    policy.read_once = false;
    policy.read_timeout = core::kStoreMessageTimeout;
    store_port_ = deps_.runtime->Port(std::string(core::kRelayStoreProtocol), policy);
  }
  return store_port_;
}

Object LabStore::Hold(const Object& command) {
  const std::string node = Text(command, "node");
  const auto size = static_cast<uint64_t>(Int(command, "size", 0));
  const auto salt = static_cast<uint8_t>(Int(command, "salt", 0));
  const core::BlobTree tree = TreeOf(BlobBytes(size, salt));
  const int64_t hold_s = Int(command, "hold_s", 0);
  const core::StoreRead read =
      Text(command, "read") == "anyone" ? core::StoreRead::kAnyone : core::StoreRead::kAccounts;
  const LabAccount& account = *deps_.account;
  core::RelayStoreClient client(std::make_shared<AmpRelayTransport>(*deps_.runtime, RelayPort(), node),
                                std::make_shared<core::FixedRelayAudience>(node), account.id,
                                [&account](const std::vector<uint8_t>& bytes) { return account.SignBare(bytes); });
  const auto began = std::chrono::steady_clock::now();
  std::optional<Roe<core::StoreResult<core::StoreHoldAnswer>>> held;
  Blocking([&] {
    const int64_t now = NowMs();
    held = client.Hold(tree.id(), size, hold_s > 0 ? now + hold_s * 1000 : 0, read, now);
  });
  Object o = Event("store_hold");
  o.set("blob_id", tree.id().ToString());
  o.set("ms", ElapsedMs(began));
  if (!*held) {
    o.set("ok", false);
    o.set("error", (*held).error().message);
    return o;
  }
  SetOutcome(o, (*held)->outcome);
  if (const auto& answer = (*held)->answer) {
    o.set("state", std::string(core::StoreStateName(answer->state)));
    o.set("chunk_count", static_cast<int64_t>(answer->chunk_count));
    uint64_t need = 0;
    for (const core::StoreChunkRange& range : answer->need) {
      need += range.to - range.from;
    }
    o.set("need_count", static_cast<int64_t>(need));
  }
  return o;
}

Object LabStore::Put(const Object& command) {
  const std::string node = Text(command, "node");
  const auto size = static_cast<uint64_t>(Int(command, "size", 0));
  const std::vector<uint8_t> bytes = BlobBytes(size, static_cast<uint8_t>(Int(command, "salt", 0)));
  const core::BlobTree tree = TreeOf(bytes);
  const LabAccount& account = *deps_.account;
  core::RelayStoreTransfer transfer(
      std::make_shared<StoreOpener>(*deps_.runtime, StorePort(), node),
      std::make_shared<core::FixedRelayAudience>(node), account.id,
      [&account](const std::vector<uint8_t>& signed_bytes) { return account.SignBare(signed_bytes); });
  MemorySource source(bytes);
  const auto began = std::chrono::steady_clock::now();
  std::optional<Roe<core::StorePutResult>> put;
  Blocking([&] { put = transfer.Put(tree, source, NowMs()); });
  Object o = Event("store_put");
  o.set("blob_id", tree.id().ToString());
  o.set("ms", ElapsedMs(began));
  if (!*put) {
    o.set("ok", false);
    o.set("error", (*put).error().message);
    return o;
  }
  SetOutcome(o, (*put)->outcome);
  o.set("complete", (*put)->complete);
  o.set("need_count", static_cast<int64_t>((*put)->need_count));
  return o;
}

Object LabStore::Get(const Object& command) {
  const std::string node = Text(command, "node");
  const auto size = static_cast<uint64_t>(Int(command, "size", 0));
  const std::vector<uint8_t> bytes = BlobBytes(size, static_cast<uint8_t>(Int(command, "salt", 0)));
  const core::BlobTree tree = TreeOf(bytes);
  const bool signed_open = command.getIf<bool>("signed").value_or(true);
  const LabAccount& account = *deps_.account;
  core::RelayStoreTransfer transfer(
      std::make_shared<StoreOpener>(*deps_.runtime, StorePort(), node),
      std::make_shared<core::FixedRelayAudience>(node), signed_open ? account.id : std::string(),
      [&account](const std::vector<uint8_t>& signed_bytes) { return account.SignBare(signed_bytes); });
  MemorySink sink;
  core::StoreGetOptions options;
  options.expected_length = size;
  const auto began = std::chrono::steady_clock::now();
  std::optional<Roe<core::StoreGetResult>> got;
  Blocking([&] { got = transfer.Get(tree.id(), sink, signed_open, NowMs(), options); });
  Object o = Event("store_get");
  o.set("blob_id", tree.id().ToString());
  o.set("ms", ElapsedMs(began));
  if (!*got) {
    o.set("ok", false);
    o.set("error", (*got).error().message);
    return o;
  }
  SetOutcome(o, (*got)->outcome);
  o.set("complete", (*got)->complete());
  o.set("matches", (*got)->complete() && sink.bytes == bytes);
  return o;
}

Object LabStore::List(const Object& command) {
  const std::string node = Text(command, "node");
  const LabAccount& account = *deps_.account;
  core::RelayStoreClient client(std::make_shared<AmpRelayTransport>(*deps_.runtime, RelayPort(), node),
                                std::make_shared<core::FixedRelayAudience>(node), account.id,
                                [&account](const std::vector<uint8_t>& bytes) { return account.SignBare(bytes); });
  std::optional<Roe<core::StoreResult<core::StoreListPage>>> listed;
  Blocking([&] { listed = client.List("", 500, NowMs()); });
  Object o = Event("store_list");
  if (!*listed) {
    o.set("ok", false);
    o.set("error", (*listed).error().message);
    return o;
  }
  SetOutcome(o, (*listed)->outcome);
  if (const auto& page = (*listed)->answer) {
    std::vector<::pp::common::Value> holds;
    for (const core::StoreHoldRow& row : page->holds) {
      Object h;
      h.set("blob_id", row.blob_id.ToString());
      h.set("size", static_cast<int64_t>(row.byte_length));
      h.set("state", std::string(core::StoreStateName(row.state)));
      holds.emplace_back(::pp::common::ObjectValue(h));
    }
    o.set("holds", Object::array(std::move(holds)));
    o.set("usage", core::StoreUsageToJson(page->usage));
  }
  return o;
}

Object LabStore::Carrier(const Object& command) {
  const std::string node = Text(command, "node");
  const std::string to = Text(command, "to");
  const int timeout_ms = static_cast<int>(Int(command, "timeout_ms", 10000));
  if (node.empty() || to.empty()) {
    return Fail("carrier", "node and to are needed");
  }
  const auto began = std::chrono::steady_clock::now();
  mesh::CircuitBridgeTarget target;
  target.target_peer_id = to; // by PeerId only: it is reached through the node
  target.target_protocol = pp::amp::kAmpCircuitCarrierProtocolId;
  struct Wait {
    bool done = false;
    std::optional<mesh::CircuitClientCoordinator::BridgeRoe> result;
  };
  auto wait = std::make_shared<Wait>();
  const mesh::CircuitTunnelId id = deps_.circuit->StartBridge(
      node, target, {}, {},
      [wait](mesh::CircuitClientCoordinator::BridgeRoe result) {
        wait->result = std::move(result);
        wait->done = true;
      },
      timeout_ms);
  if (!deps_.until([&] { return wait->done; }, timeout_ms + 2000) || !wait->result || !*wait->result ||
      !(*wait->result)->session) {
    deps_.circuit->CancelTunnel(id);
    Object o =
        Fail("carrier", wait->result && !*wait->result ? (*wait->result).error().message : std::string("no bridge"));
    o.set("ms", ElapsedMs(began));
    return o;
  }
  const std::shared_ptr<pp::amp::ChannelSession> session = (*wait->result)->session;
  auto nested = std::make_shared<std::optional<pp::amp::LinkRoe>>();
  deps_.runtime->EstablishNestedOverCarrier(to, session, true,
                                            [nested](pp::amp::LinkRoe linked) { *nested = std::move(linked); });
  const int left = std::max(1000, timeout_ms - static_cast<int>(ElapsedMs(began)));
  if (!deps_.until([&] { return nested->has_value(); }, left) || !**nested) {
    session->CloseQuiet();
    deps_.circuit->CancelTunnel(id);
    Object o = Fail("carrier", nested->has_value() ? (**nested).error().message : std::string("timeout"));
    o.set("ms", ElapsedMs(began));
    return o;
  }
  carriers_[to] = Bridge{id, session};
  Object o = Event("carrier");
  o.set("ok", true);
  o.set("ms", ElapsedMs(began));
  std::vector<::pp::common::Value> kinds;
  for (const auto& link : deps_.runtime->LinksOfPeer(to)) {
    kinds.emplace_back(std::string(PathKindName(link.path_kind)));
  }
  o.set("links", Object::array(std::move(kinds)));
  return o;
}

} // namespace pp::node::lab
